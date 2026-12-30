// Archive — looks into an archive, takes things out of it, and makes one.
//
// The app never reads an archive itself: the desktop does that for it (xkit/files_client.h),
// in a program of its own that can reach nothing else, and puts files in place under the
// same rules as Files: nothing half done, nothing replaced without asking, Undo.

#include "browse.h"
#include "xkit/application.h"
#include "xkit/dialog.h"
#include "xkit/translator.h"
#include "xkit/element.h"
#include "xkit/file_dialog.h"
#include "xkit/files_client.h"
#include "xkit/files_spoken.h"
#include "xkit/list_view.h"
#include "xkit/menu.h"
#include "xkit/overlay.h"
#include "xkit/theme.h"
#include "xkit/widget.h"
#include "xkit/xbus_client.h"
#include <cerrno>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "shared/icons.h"

using namespace fbx::xkit;
using namespace fbx::shared;
using namespace archive_app;

namespace {

using Widgets = std::vector<std::shared_ptr<Widget>>;
constexpr ThemeRole kDim = ThemeRole::TextSecondary, kBar = ThemeRole::Surface, kBlue = ThemeRole::AccentSubtle;

// As files::size says it, but for "bytes", which is a word in the desktop's language.
std::string sizeText(uint64_t n) {
    return n < 1000 ? fbx::xkit::trf(n == 1 ? "{0} byte" : "{0} bytes", {std::to_string(n)}) : files::size(n);
}
// What the desktop says of a job, in its language.
std::string inWords(std::string_view s) { return files::spoken(s, [](std::string_view t) { return fbx::xkit::tr(t); }); }
std::string things(size_t n) { return fbx::xkit::trf(n == 1 ? "{0} file" : "{0} files", {std::to_string(n)}); }
std::string shorter(const std::string& s) {
    if (s.size() <= 60) return s;
    size_t n = 57;
    while (n && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "…";
}

class Archive {
public:
    std::shared_ptr<Widget> build() {
        title_ = label("No archive is open", textSize(TextRole::Subtitle), ThemeRole::Text);
        up_ = button(ICON_ARROW_UP "  " + fbx::xkit::tr("Up"), [this] { up(); });
        auto header = row({});
        const Widgets in_header{up_, title_, gap(), button("Open…", [this] { pick(); }), button("New Archive…", [this] { make(); })};
        header->setBackgroundColor(kBar);

        list_ = std::make_shared<ListViewWidget>();
        list_->setAccessibilityLabel(fbx::xkit::tr("What's in the archive"));
        list_->setOnOpen([this](size_t i) {
            if (i >= shown_.size()) return;
            if (shown_[i].folder()) go(shown_[i].path);
            else list_->pick(i, !list_->picked(i));
        });
        list_->setOnMenu([this](size_t i, float x, float y) { menu(i, x, y); });
        list_->setOnPicked([this] { showBar(); });
        none_ = label("Open an archive, or drop one here. “New Archive” packs a file or a folder.", textSize(TextRole::Subtitle), kDim);
        auto none = std::make_shared<FlexColumn>(Widgets{none_});
        none->setPadding(24);
        none_box_ = none;

        bar_ = row({});
        bar_->setBackgroundColor(kBlue);
        job_text_ = label("", textSize(TextRole::Body), ThemeRole::Text);
        job_bar_ = std::make_shared<ProgressBarWidget>(0.0f);
        job_bar_->setFixedSize(220, 6);
        job_row_ = row({job_text_, gap(), job_bar_, button("Cancel", [this] { cancel(); })});
        job_row_->setBackgroundColor(kBlue);
        status_ = label("", textSize(TextRole::Body), kDim);
        undo_ = button("Undo", [this] { if (!busy()) run(FilesVerb::Undo, {}); });
        auto footer = std::make_shared<FlexRow>(Widgets{status_, gap(), undo_});
        footer->setPadding(8);
        footer->setCrossAxisAlignment(CrossAxisAlignment::Center);
        footer->setBackgroundColor(ThemeRole::Surface);
        undo_->setVisibility(false);
        job_row_->setVisibility(false);

        auto scroll = std::make_shared<ScrollViewWidget>(list_);
        scroll->setFlexGrow(1.0f);
        auto root = std::make_shared<FlexColumn>();
        root->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        root->setBackgroundColor(ThemeRole::Background);
        lay_out_ = [this, r = std::weak_ptr(root), header, in_header, scroll, footer] {
            const auto all = r.lock();
            if (!all) return;
            all->clearChildren();
            header->clearChildren();
            for (const auto& w : in_header) if (w->isVisible()) header->addChild(w);
            for (const std::shared_ptr<Widget>& w : Widgets{header, none_box_, scroll, bar_, job_row_, footer})
                if (w->isVisible()) all->addChild(w);
            XApplication::requestFrame();
        };
        refresh();
        return root;
    }

    void start(XBusClient& bus, const std::string& path) {
        XApplication::setTitle(fbx::xkit::tr("Archive"));
        bus.OnBroadcast([this](const XBusMessage& m) {
            if (XFileDialog::handleBroadcast(m)) return;
            if (std::strncmp(m.service_name_, "com.freebsdx.Files", sizeof(m.service_name_)) != 0 ||
                m.opcode_ != static_cast<uint32_t>(FilesOpcode::Event)) return;
            FilesEvent e{};
            std::memcpy(&e, m.payload_, sizeof(e));
            e.text_[sizeof(e.text_) - 1] = '\0';
            event(e);
        });
        XApplication::setOnDrop("text/uri-list", [this](float, float, const std::string& s) {
            std::string p = s.substr(0, s.find_first_of("\r\n"));
            if (p.starts_with("file://")) p = p.substr(7);
            if (p.empty() || busy()) return;
            if (files::isArchive(p)) open(p);
            else say("That isn't an archive. “New Archive” packs a file or a folder.");
        });
        XApplication::setOnShortcut([this](const InputMessage& e) { return key(e); });
        if (!path.empty()) open(path);
    }

    void closing() {
        if (!job_) { XApplication::closeWindow(); return; }
        Dialog::confirm("Stop and close?", "What's being done isn't finished, and nothing of it will be there.", "Stop and Close", [] { XApplication::closeWindow(); });
    }

private:
    static std::shared_ptr<TextWidget> label(std::string s, float size, ThemeRole c) {
        auto t = std::make_shared<TextWidget>(fbx::xkit::tr(s), size);
        t->setColor(c);
        return t;
    }
    static std::shared_ptr<ButtonWidget> button(const std::string& s, std::function<void()> f) {
        auto b = std::make_shared<ButtonWidget>(std::make_shared<TextWidget>(fbx::xkit::tr(s), textSize(TextRole::Body)), std::move(f));
        b->setPadding(8);
        b->setBorderRadius(radius::control);
        return b;
    }
    static std::shared_ptr<Widget> gap() { return std::make_shared<Spacer>(1, 1, /*flexible=*/true); }
    static std::shared_ptr<FlexRow> row(Widgets in) {
        auto r = std::make_shared<FlexRow>(std::move(in));
        r->setPadding(12);
        r->setGap(8);
        r->setCrossAxisAlignment(CrossAxisAlignment::Center);
        return r;
    }
    void say(const std::string& s) { status_->setText(fbx::xkit::tr(s)); XApplication::requestFrame(); }
    [[nodiscard]] bool busy() {
        if (!job_ && !starting_) return false;
        say("Wait until what's being done is finished.");
        return true;
    }
    [[nodiscard]] std::string name() const { return files::shown(lastOf(path_)); }
    [[nodiscard]] std::string folderOf() const { const std::string p = parentOf(path_); return p.empty() ? "/" : p; }

    // ── The archive ──────────────────────────────────────────────────────────

    void open(const std::string& path, const std::string& password = {}) {
        say("Opening…");
        const uint32_t n = ++asked_;
        files::call(FilesOpcode::ArchiveList, {path, password}, [this, n, path, password](files::Reply r) {
            if (n != asked_) return;
            if (r.error == ENEEDAUTH || r.error == EAUTH) {
                say(summary_);                                  // (not "Opening…" for good after Cancel)
                ask(files::shown(lastOf(path)), r.error == EAUTH, [this, path](const std::string& p) { open(path, p); });
                return;
            }
            if (r.error) {
                say(fbx::xkit::trf("“{0}” can't be opened. {1}", {shorter(files::shown(lastOf(path))), fbx::xkit::tr(r.text)}));
                return;
            }
            path_ = path;
            password_ = password;
            at_.clear();
            all_ = files::entries(r.data);
            const Sum s = sum(all_);
            XApplication::setTitle(fbx::xkit::tr("Archive") + " — " + name());
            summary_ = things(s.files) + "  ·  " + sizeText(static_cast<uint64_t>(s.bytes)) + (s.locked ? "  ·  " + fbx::xkit::tr("needs its password to be extracted") : "");
            say(summary_);
            refresh();
        });
    }

    void go(const std::string& folder, const std::string& show = {}) {
        at_ = folder;
        refresh();
        for (size_t i = 0; i < shown_.size(); ++i) if (shown_[i].path == show) { list_->show(i); return; }
        list_->showTop();
    }
    void up() { if (!at_.empty()) go(parentOf(at_), at_); }

    void refresh() {
        shown_ = inside(all_, at_);
        std::vector<ListRow> rows;
        for (const auto& e : shown_) {
            ListRow r{files::shown(e.name), e.folder() ? ListRow::Icon::Folder : ListRow::Icon::File, {}, false};
            r.cells = {e.folder() ? "" : sizeText(static_cast<uint64_t>(e.size)), files::date(e.mtime)};
            if (e.locked) r.detail = ICON_LOCK;
            rows.push_back(std::move(r));
        }
        list_->setColumns({{90.0f, true}, {150.0f, false}});
        list_->setRows(std::move(rows));
        if (!path_.empty()) {
            std::string t = name();
            for (size_t i = 0; i < at_.size();) {
                const size_t end = std::min(at_.find('/', i), at_.size());
                t += "  ›  " + files::shown(at_.substr(i, end - i));
                i = end + 1;
            }
            title_->setText(t.size() > 90 ? "…  ›  " + files::shown(lastOf(at_.empty() ? path_ : at_)) : t);
        }
        up_->setVisibility(!at_.empty());
        none_->setText(fbx::xkit::tr(path_.empty() ? "Open an archive, or drop one here. “New Archive” packs a file or a folder." : "(empty)"));
        none_box_->setVisibility(shown_.empty());
        showBar();
    }

    void showBar() {
        const size_t n = list_->pickedCount();
        bar_->clearChildren();
        bar_->setVisibility(!path_.empty());
        if (!path_.empty()) {
            Widgets w{label(n ? fbx::xkit::trf("{0} selected", {std::to_string(n)}) : "Everything in it", textSize(TextRole::Subtitle), ThemeRole::Text), gap()};
            if (n) w.push_back(button("Clear", [this] { list_->pickNone(); }));
            w.push_back(button("Extract To…", [this] { extractTo(chosen()); }));
            auto here = button("Extract Here", [this] { extract(folderOf(), chosen()); });
            here->setColor(ThemeRole::AccentText);
            w.push_back(here);
            for (const auto& c : w) bar_->addChild(c);
        }
        if (lay_out_) lay_out_();
    }
    // What's picked; nothing is all of it.
    [[nodiscard]] std::vector<std::string> chosen() const {
        std::vector<std::string> out;
        for (const size_t i : list_->pickedRows()) if (i < shown_.size()) out.push_back(shown_[i].path);
        return out;
    }

    void menu(size_t i, float x, float y) {
        if (i >= shown_.size()) return;
        std::vector<std::string> what = list_->picked(i) ? chosen() : std::vector<std::string>{shown_[i].path};
        const std::string count = std::to_string(what.size());
        const bool one = what.size() == 1;
        std::vector<MenuItem> m;
        if (shown_[i].folder() && what.size() == 1) m.push_back({"Open", [this, p = shown_[i].path] { go(p); }});
        if (!list_->picked(i)) m.push_back({"Select", [this, i] { list_->pick(i, true); }});
        m.push_back({one ? fbx::xkit::tr("Extract Here") : fbx::xkit::trf("Extract {0} Items Here", {count}), [this, what] { extract(folderOf(), what); }});
        m.push_back({one ? fbx::xkit::tr("Extract To…") : fbx::xkit::trf("Extract {0} Items To…", {count}), [this, what] { extractTo(what); }});
        Menu::showAt(x, y, std::move(m));
    }

    // ── Out of it, and into a new one ────────────────────────────────────────

    void extractTo(std::vector<std::string> what) {
        if (busy()) return;
        XFileDialog::openFile(*XApplication::getBus(), fbx::xkit::tr("Extract To…"), kPickFolder,
                              [this, what = std::move(what)](const std::string& to) { if (!to.empty()) extract(to, what); });
    }
    void extract(const std::string& to, const std::vector<std::string>& what) {
        if (path_.empty() || busy()) return;
        to_ = to;
        what_ = what;
        std::vector<std::string> with{path_, to, password_};
        with.insert(with.end(), what.begin(), what.end());
        run(FilesVerb::Unpack, with);
    }
    void pick() {
        if (busy()) return;
        XFileDialog::openFile(*XApplication::getBus(), fbx::xkit::tr("Open Archive"), "*/*", [this](const std::string& p) { if (!p.empty()) open(p); });
    }
    void make() {
        if (busy()) return;
        XFileDialog::openFile(*XApplication::getBus(), fbx::xkit::tr("Select a file or folder to pack"), kPickAny, [this](const std::string& p) {
            if (p.empty() || p == "/" || busy()) return;
            std::string base = lastOf(p);
            made_ = parentOf(p) + "/" + base + ".zip";
            run(FilesVerb::Pack, {made_, p});
        });
    }

    // ── A job ────────────────────────────────────────────────────────────────

    [[nodiscard]] const char* doing() const { return verb_ == FilesVerb::Pack ? "Packing" : verb_ == FilesVerb::Undo ? "Undoing" : "Extracting"; }
    void run(FilesVerb verb, const std::vector<std::string>& with) {
        starting_ = true;
        verb_ = verb;
        files::call(FilesOpcode::Start, FilesJob{verb}, with, [this](files::Reply r) {
            starting_ = false;
            if (r.error) { say(r.text); return; }
            job_ = r.job;
            since_ = std::chrono::steady_clock::now();
            say(fbx::xkit::tr(doing()) + "…");
        });
    }
    void cancel() {
        if (!job_) return;
        files::call(FilesOpcode::Cancel, FilesAnswer{job_, 0, 0}, {}, nullptr);
        job_text_->setText(fbx::xkit::tr("Stopping…"));
        dropCard();
    }
    void event(const FilesEvent& e) {
        if (e.job_ != job_) return;
        switch (e.kind_) {
            case FilesEventKind::Progress:
                if (!job_row_->isVisible() && std::chrono::steady_clock::now() - since_ > std::chrono::milliseconds(300)) {
                    job_row_->setVisibility(true);
                    if (lay_out_) lay_out_();
                }
                job_text_->setText(fbx::xkit::trf("{0} “{1}”", {fbx::xkit::tr(doing()), shorter(files::shown(e.text_))}));
                job_bar_->setValue(e.total_ ? static_cast<float>(static_cast<double>(e.bytes_) / static_cast<double>(e.total_)) : 0.0f);
                break;
            case FilesEventKind::Question: question(e); break;
            case FilesEventKind::Done:
                job_ = 0;
                dropCard();
                job_row_->setVisibility(false);
                undo_->setVisibility(e.folder_ != 0);
                if (lay_out_) lay_out_();
                if (verb_ == FilesVerb::Unpack && (e.error_ == ENEEDAUTH || e.error_ == EAUTH)) {
                    say(summary_);
                    ask(name(), e.error_ == EAUTH, [this](const std::string& p) { password_ = p; extract(to_, what_); });
                    break;
                }
                say(inWords(e.text_));
                if (verb_ == FilesVerb::Unpack) list_->pickNone();
                if (e.failed_) Dialog::alert(verb_ == FilesVerb::Undo ? "Not everything could be undone" : "Not everything could be done", inWords(e.text_));
                break;
        }
        XApplication::requestFrame();
    }

    // ── Cards over the window ────────────────────────────────────────────────

    void card(Widgets in, std::function<void()> esc) {
        dropCard();
        auto c = std::make_shared<FlexColumn>(std::move(in));
        c->setGap(12);
        c->setPadding(20);
        c->setBackgroundColor(ThemeRole::SurfaceRaised);
        c->setRaised(true);
        c->setBorderRadius(radius::card);
        c->setFixedSize(460.0f * textScale(), 0);
        c->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        OverlaySpec spec;
        spec.content = c;
        spec.centered = true;
        spec.modal = true;
        esc_ = std::move(esc);
        card_ = OverlayManager::instance().show(std::move(spec));
        XApplication::requestFrame();
    }
    void dropCard() {
        esc_ = nullptr;
        if (card_) OverlayManager::instance().dismiss(std::exchange(card_, 0));
        XApplication::requestFrame();
    }
    static std::shared_ptr<Widget> buttons(Widgets in) {
        auto r = std::make_shared<FlexRow>(std::move(in));
        r->setGap(8);
        r->setMainAxisAlignment(MainAxisAlignment::End);
        return r;
    }
    void ask(const std::string& what, bool again, std::function<void(const std::string&)> then) {
        auto field = std::make_shared<TextInputWidget>();
        field->setPasswordMode(true);
        field->setPadding(8);
        field->setBackgroundColor(ThemeRole::Background);
        field->setBorderRadius(radius::control);
        field->setAccessibilityLabel(fbx::xkit::tr("Password"));
        field->setFixedSize(380, 40);
        field->setAutofocus(true);
        auto done = [this, field, then] {
            const std::string s = field->text();
            if (s.empty()) return;
            dropCard();
            then(s);
        };
        field->setOnSubmit([done](const std::string&) { XApplication::post(done); });
        auto ok = button("OK", done);
        ok->setColor(ThemeRole::AccentText);
        card({std::make_shared<TextWidget>(fbx::xkit::tr(again ? "That isn't its password" : "It needs a password"), textSize(TextRole::Title)), std::make_shared<TextWidget>("“" + shorter(what) + "”", textSize(TextRole::Subtitle)), field,
              buttons({button("Cancel", [this] { dropCard(); }), ok})}, [] {});
    }
    void question(const FilesEvent& e) {
        auto rest = std::make_shared<CheckboxWidget>(false);
        rest->setAccessibilityLabel(fbx::xkit::tr("Do the same for the others"));
        auto answer = [this, rest, job = e.job_](uint32_t choice) {
            files::call(FilesOpcode::Answer, FilesAnswer{job, choice, rest->checked() ? 1u : 0u}, {}, nullptr);
            dropCard();
        };
        auto keep = button("Keep Both", [answer] { answer(2); });
        keep->setColor(ThemeRole::AccentText);
        Widgets in{std::make_shared<TextWidget>(fbx::xkit::tr("That name is taken"), textSize(TextRole::Title)),
                   std::make_shared<TextWidget>(fbx::xkit::trf("“{0}” is there already.", {shorter(files::shown(e.text_))}), textSize(TextRole::Subtitle)),
                   std::make_shared<TextWidget>(fbx::xkit::tr(e.folder_ ? "Replacing it moves the folder that's there to the Trash, with all that's in it." : "Replacing it moves the one that's there to the Trash."), textSize(TextRole::Body))};
        if (what_.size() > 1 && verb_ == FilesVerb::Unpack) {
            auto same = std::make_shared<FlexRow>(Widgets{rest, std::make_shared<TextWidget>(fbx::xkit::tr("Do the same for the others"), textSize(TextRole::Body))});
            same->setGap(8);
            same->setCrossAxisAlignment(CrossAxisAlignment::Center);
            in.push_back(same);
        }
        in.push_back(buttons({button("Stop", [answer] { answer(4); }), button("Skip", [answer] { answer(3); }), button("Replace", [answer] { answer(1); }), keep}));
        card(std::move(in), [job = e.job_] { files::call(FilesOpcode::Answer, FilesAnswer{job, 4, 0}, {}, nullptr); });
    }

    // ── Keys ─────────────────────────────────────────────────────────────────

    bool key(const InputMessage& e) {
        if (e.type_ != InputEventType::KeyPress || e.value_b_ == 0) return false;
        const int k = e.value_a_;
        auto& over = OverlayManager::instance();
        for (const auto& o : over.overlays()) {
            if (!o.interactive) continue;
            if (k != 1) return false;                                          // Esc
            if (card_) { const auto f = std::move(esc_); dropCard(); if (f) f(); }
            else if (!over.overlays().back().modal) over.dismissTop();
            return true;
        }
        const bool ctrl = e.modifiers_ & 2u, alt = e.modifiers_ & 4u;
        if (e.modifiers_ & 8u) return false;
        if (ctrl && k == 24) { pick(); return true; }                          // O
        if (ctrl && k == 30) { list_->pickAll(); return true; }                // A
        if (ctrl && k == 44) { if (undo_->isVisible() && !busy()) run(FilesVerb::Undo, {}); return true; }   // Z
        if (ctrl) return false;
        if ((k == 14 || (alt && k == 103)) && !at_.empty()) { up(); return true; }   // Backspace, Alt+Up
        if (k == 1 && list_->pickedCount()) { list_->pickNone(); return true; }
        return false;
    }

    std::string path_, password_, at_, summary_, to_, made_;
    std::vector<std::string> what_;
    std::vector<Entry> all_, shown_;
    uint32_t asked_ = 0, job_ = 0;
    bool starting_ = false;
    FilesVerb verb_{FilesVerb::Unpack};
    std::chrono::steady_clock::time_point since_{};
    uint64_t card_ = 0;
    std::function<void()> esc_, lay_out_;
    std::shared_ptr<TextWidget> title_, status_, job_text_, none_;
    std::shared_ptr<Widget> none_box_;
    std::shared_ptr<ListViewWidget> list_;
    std::shared_ptr<ButtonWidget> up_, undo_;
    std::shared_ptr<FlexRow> bar_, job_row_;
    std::shared_ptr<ProgressBarWidget> job_bar_;
};

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    for (int i = 1; i + 1 < argc; ++i) if (std::strcmp(argv[i], "--open") == 0) { path = argv[i + 1]; break; }
    if (path.empty() && argc == 2 && argv[1][0] != '-') path = argv[1];
    ::tzset();                                              // (before the sandbox)
    Archive app;
    const auto root = app.build();
    XApplication::setOnCloseRequest([&app] { app.closing(); });
    return XApplication::Run(root, "/tmp/freebsdx.sock", false, false, [&](XBusClient& bus) { app.start(bus, path); });
}
