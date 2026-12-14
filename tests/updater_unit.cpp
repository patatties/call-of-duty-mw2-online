// Unit-tests voor src/common/updater.h. Gebruik: mw2-updater-test <fixture-map>
// De fixture-map (door tests\updater-test.ps1 gemaakt) bevat: good.zip, evil.zip, bad-crc.zip, expected\ (uitgepakt origineel).
#include "../src/common/updater.h"

#include <cstdio>
#include <iostream>

using namespace mw2upd;
static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FOUT  %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static void TestSemver() {
    CHECK(CompareVersionStrings("1.2.3", "1.2.3") == 0);
    CHECK(CompareVersionStrings("v1.2.4", "1.2.3") == 1);
    CHECK(CompareVersionStrings("1.10.0", "1.9.9") == 1);
    CHECK(CompareVersionStrings("0.1.0-dev+abc123", "0.1.0") == -1);   // pre-release < release
    CHECK(CompareVersionStrings("0.2.0", "0.1.0-dev+abc123") == 1);
    CHECK(CompareVersionStrings("1.0.0+build1", "1.0.0+build2") == 0);  // build-metadata telt niet
    CHECK(CompareVersionStrings("1.0.0-alpha", "1.0.0-alpha.1") == -1);
    CHECK(CompareVersionStrings("1.0.0-alpha.2", "1.0.0-alpha.10") == -1);
    CHECK(CompareVersionStrings("1.0.0-alpha", "1.0.0-beta") == -1);
    CHECK(CompareVersionStrings("1.0.0-1", "1.0.0-alpha") == -1);
    CHECK(!ParseSemVer("").ok);
    CHECK(!ParseSemVer("abc").ok);
    CHECK(!ParseSemVer("1").ok);
    CHECK(!ParseSemVer("1.x.3").ok);
    CHECK(!ParseSemVer("1.2.3.4").ok);
    CHECK(ParseSemVer("v2.0").ok);
    CHECK(StripV("v1.2.3") == "1.2.3");
}

static void TestSha() {
    CHECK(Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Crc32("123456789", 9) == 0xCBF43926u);
}

static void TestJsonRelease() {
    std::string body = R"({"url":"x","tag_name":"v1.4.2","name":"Rel \u00e9\ud83d\ude00","assets":[
        {"name":"mw2mod-1.4.2.zip","browser_download_url":"https://github.com/patatties/call-of-duty-mw2-online/releases/download/v1.4.2/mw2mod-1.4.2.zip","size":1234,"x":[1,2,{"a":null}]},
        {"name":"checksums.txt","browser_download_url":"https://h/c","size":10},
        {"name":"","browser_download_url":"u"}], "draft":false, "n":-1.5e2})";
    Release r; std::string err;
    CHECK(ParseRelease(body, r, err));
    CHECK(r.tag == "v1.4.2" && r.version == "1.4.2");
    CHECK(r.assets.size() == 2);
    CHECK(r.Find("mw2mod-1.4.2.zip") && r.Find("mw2mod-1.4.2.zip")->size == 1234);
    CHECK(r.Find("nope") == nullptr);
    Json j; CHECK(ParseJson(body, j)); CHECK(j.Str_("name") == "Rel \xC3\xA9\xF0\x9F\x98\x80");
    CHECK(!ParseRelease("{", r, err));
    CHECK(!ParseRelease("[]", r, err));
    CHECK(!ParseRelease("{\"tag_name\":\"nightly\"}", r, err));
    CHECK(!ParseRelease("{\"assets\":[]}", r, err));
    CHECK(!ParseRelease("{\"tag_name\":\"v1.0.0\"} trailing", r, err));
    std::string deep(100, '['); Json dj; CHECK(!ParseJson(deep, dj));
}

static void TestChecksums() {
    std::string h1(64, 'a'), h2 = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
    auto m = ParseChecksums(h1 + "  mw2mod-1.0.0.zip\r\n" + h2 + " *stub.exe\n\n# comment\nkort  x\n" + h1 + "mw2.txt\n");
    CHECK(m.size() == 2);
    CHECK(m["mw2mod-1.0.0.zip"] == h1);
    CHECK(m["stub.exe"] == "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    CHECK(ParseChecksums("").empty());
}

static void TestPaths() {
    CHECK(SafeRelPath("a/b/c.txt") == "a\\b\\c.txt");
    CHECK(SafeRelPath("a\\b.txt") == "a\\b.txt");
    CHECK(SafeRelPath("dir/") == "dir");
    CHECK(SafeRelPath("./x.txt") == "x.txt");
    CHECK(SafeRelPath("../x.txt").empty());
    CHECK(SafeRelPath("a/../../x.txt").empty());
    CHECK(SafeRelPath("/etc/passwd").empty());
    CHECK(SafeRelPath("\\\\server\\share\\x").empty());
    CHECK(SafeRelPath("C:\\Windows\\x.dll").empty());
    CHECK(SafeRelPath("a:b").empty());
    CHECK(SafeRelPath("x.txt:stream").empty());
    CHECK(SafeRelPath("con.").empty());
    CHECK(SafeRelPath("a/b ").empty());
    CHECK(SafeRelPath("").empty());
}

static std::string Slurp(const fs::path& p) { return ReadFileAll(p); }

static void TestZip(const fs::path& fx) {
    std::vector<ZipEntry> es; std::string err;
    std::string d = Slurp(fx / "good.zip");
    CHECK(!d.empty());
    CHECK(ZipList(d, es, err));
    CHECK(es.size() >= 4);
    bool sawDeflate = false, sawStored = false;
    for (auto& e : es) { if (e.method == 8) sawDeflate = true; if (e.method == 0 && !e.IsDir()) sawStored = true; }
    CHECK(sawDeflate);
    (void)sawStored;
    // Alles uitpakken en vergelijken met het origineel
    fs::path out = fx / "unpacked";
    std::vector<std::string> rel;
    CHECK(ExtractZip(fx / "good.zip", out, &rel, err));
    CHECK(!rel.empty());
    for (auto& r : rel) {
        fs::path a = out / WidenU(r), b = fx / "expected" / WidenU(r);
        CHECK(fs::exists(b));
        CHECK(Sha256File(a) == Sha256File(b));
    }
    size_t origCount = 0; for (auto& e : fs::recursive_directory_iterator(fx / "expected")) if (e.is_regular_file()) ++origCount;
    CHECK(origCount == rel.size());
    // Onveilige paden worden geweigerd
    CHECK(!ExtractZip(fx / "evil.zip", fx / "evil-out", nullptr, err));
    CHECK(err.find("onveilig") != std::string::npos);
    CHECK(!fs::exists(fx / "evil.txt") && !fs::exists(fx.parent_path() / "evil.txt"));
    // Beschadigde CRC / afgekapte zip
    CHECK(!ExtractZip(fx / "bad-crc.zip", fx / "crc-out", nullptr, err));
    CHECK(!err.empty());
    std::string trunc = d.substr(0, d.size() / 2);
    CHECK(!ZipList(trunc, es, err));
    CHECK(!ZipList("niet een zip bestand, helemaal niet echt", es, err));
    // Corrupte deflate-data mag niet crashen
    std::string z = d;
    for (size_t i = 40; i < 200 && i < z.size(); ++i) z[i] = (char)(z[i] ^ 0x5A);
    if (ZipList(z, es, err)) for (auto& e : es) { std::string o; ZipRead(z, e, o, err); }
    CHECK(true);
}

static void Put16(std::string& s, unsigned v) { s += (char)(v & 255); s += (char)(v >> 8); }
static void Put32(std::string& s, uint32_t v) { Put16(s, v & 0xFFFF); Put16(s, v >> 16); }
// Zip met stored-entries (methode 0), met de hand gebouwd.
static std::string MakeStoredZip(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string z, cd;
    for (auto& [name, data] : files) {
        uint32_t off = (uint32_t)z.size(), crc = Crc32(data.data(), data.size());
        Put32(z, 0x04034b50); Put16(z, 20); Put16(z, 0); Put16(z, 0); Put16(z, 0); Put16(z, 0);
        Put32(z, crc); Put32(z, (uint32_t)data.size()); Put32(z, (uint32_t)data.size()); Put16(z, (unsigned)name.size()); Put16(z, 0);
        z += name; z += data;
        Put32(cd, 0x02014b50); Put16(cd, 20); Put16(cd, 20); Put16(cd, 0); Put16(cd, 0); Put16(cd, 0); Put16(cd, 0);
        Put32(cd, crc); Put32(cd, (uint32_t)data.size()); Put32(cd, (uint32_t)data.size()); Put16(cd, (unsigned)name.size());
        Put16(cd, 0); Put16(cd, 0); Put16(cd, 0); Put16(cd, 0); Put32(cd, 0); Put32(cd, off); cd += name;
    }
    uint32_t cdOff = (uint32_t)z.size();
    z += cd;
    Put32(z, 0x06054b50); Put16(z, 0); Put16(z, 0); Put16(z, (unsigned)files.size()); Put16(z, (unsigned)files.size());
    Put32(z, (uint32_t)cd.size()); Put32(z, cdOff); Put16(z, 0);
    return z;
}

static void TestStoredZip(const fs::path& fx) {
    fs::path zp = fx / "stored.zip";
    fs::create_directories(fx);
    std::string a = "hallo wereld", b(5000, 'x');
    { std::ofstream f(zp, std::ios::binary); std::string z = MakeStoredZip({{"a.txt", a}, {"sub/b.bin", b}}); f.write(z.data(), (std::streamsize)z.size()); }
    std::string err; std::vector<std::string> rel;
    CHECK(ExtractZip(zp, fx / "stored-out", &rel, err));
    CHECK(rel.size() == 2);
    CHECK(ReadFileAll(fx / "stored-out" / "a.txt") == a);
    CHECK(ReadFileAll(fx / "stored-out" / "sub" / "b.bin") == b);
    // dubbele ".." via backslash
    { std::ofstream f(fx / "stored-evil.zip", std::ios::binary); std::string z = MakeStoredZip({{"..\\x.txt", a}}); f.write(z.data(), (std::streamsize)z.size()); }
    CHECK(!ExtractZip(fx / "stored-evil.zip", fx / "stored-evil-out", nullptr, err));
}

int main(int argc, char** argv) {
    if (argc < 2) { std::puts("gebruik: mw2-updater-test <fixture-map>"); return 2; }
    fs::path fx = argv[1];
    TestSemver(); TestSha(); TestJsonRelease(); TestChecksums(); TestPaths(); TestZip(fx); TestStoredZip(fx);
    std::printf("%d controles, %d fout(en)\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
