#include "../src/browse.h"
#include <gtest/gtest.h>

using namespace archive_app;

namespace {
Entry e(const char* name, int kind = 0, int64_t size = 1, bool locked = false) {
    Entry x;
    x.name = name;
    x.kind = static_cast<uint8_t>(kind);
    x.size = size;
    x.locked = locked;
    return x;
}
std::string names(const std::vector<Entry>& v) {
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : " ") + x.name;
    return s;
}
const std::vector<Entry> kAll = {e("b", 1), e("b/10.txt"), e("b/9.txt"), e("b/in", 1), e("b/in/deep"), e("bb", 1), e("bb/x"), e("a"), e("a", 0, 7)};
}  // namespace

TEST(Browse, OneFolderAtATime) {
    EXPECT_EQ("b bb a", names(inside(kAll, "")));
    EXPECT_EQ(7, inside(kAll, "").back().size) << "there twice: the later one";
    EXPECT_EQ("in 9.txt 10.txt", names(inside(kAll, "b")));
    EXPECT_EQ("b/in", inside(kAll, "b")[0].path);
    EXPECT_EQ("deep", names(inside(kAll, "b/in")));
    EXPECT_EQ("", names(inside(kAll, "nowhere")));
    EXPECT_EQ("b", parentOf("b/in"));
    EXPECT_EQ("", parentOf("b"));
}

TEST(Browse, Sum) {
    const Sum s = sum({e("d", 1, 50), e("d/a", 0, 3), e("d/b", 0, 4, true)});
    EXPECT_EQ(2u, s.files);
    EXPECT_EQ(7, s.bytes);
    EXPECT_TRUE(s.locked);
}

TEST(Browse, WhatItOpens) {
    EXPECT_TRUE(files::isArchive("Photos.ZIP"));
    EXPECT_TRUE(files::isArchive("x.tar.gz"));
    EXPECT_FALSE(files::isArchive("notes.txt"));
    EXPECT_FALSE(files::isArchive(".zip"));
}
