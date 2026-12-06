#!/usr/bin/env python3
"""Exercise the production release parser against nested and malformed responses."""
from pathlib import Path
import os, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[2]
TEST = r'''
#include <cassert>
#include "platform/ctr/update_json.hpp"
using namespace devilution;
int main() {
  assert(CtrJsonString(R"({"body":"release notes with tag_name", "assets":[{"tag_name":"evil"}], "tag_name":"v1.2.3"})", "tag_name") == "v1.2.3");
  assert(!CtrJsonString(R"({"assets":[{"tag_name":"nested"}]})", "tag_name"));
  assert(!CtrJsonString(R"({"tag_name":42})", "tag_name"));
  assert(CtrJsonString(R"({"tag_name":"valid"})", "tag_name") == "valid");
  assert(!CtrJsonString(R"({"tag_name":"v1.2")", "tag_name"));
  assert(!CtrJsonString(R"({"tag_name":"v1"} {"tag_name":"v2"})", "tag_name"));
  assert(!CtrJsonString(R"([{"status":"ahead"}])", "status"));
  assert(CtrJsonString(R"({"commits":[{"status":"behind"}],"status":"ahead"})", "status") == "ahead");
  assert(CtrJsonString(R"({"url":"https:\/\/github.com"})", "url") == "https://github.com");
  assert(!CtrValidReleaseTag("v1/../../other"));
  assert(!CtrValidReleaseTag(""));
  assert(!CtrValidReleaseTag(std::string(101, 'a')));
  assert(CtrValidReleaseTag("3ds-v1.6.0-test_2"));
  std::string large = "{\"assets\":[";
  for (int i = 0; i < 500; ++i) large += (i ? "," : "") + std::string("{\"tag_name\":\"nested\"}");
  large += "],\"tag_name\":\"v9.0\"}";
  assert(CtrJsonString(large, "tag_name") == "v9.0");

  // Release asset parsing: exact devil-3ds preference, https validation, size limits, nested safety.
  constexpr const char *releaseJson = R"({
    "author": {"assets": [{"name": "devil-3ds.cia", "size": 999, "browser_download_url": "https://evil.example/a.cia"}]},
    "tag_name": "v3.31",
    "assets": [
      {"name": "other.cia", "size": 1234, "browser_download_url": "https:\/\/github.com\/other.cia"},
      {"name": "bad-http.cia", "size": 2000, "browser_download_url": "http://github.com/bad.cia"},
      {"name": "zero-size.cia", "size": 0, "browser_download_url": "https://github.com/zero.cia"},
      {"name": "huge.cia", "size": 99999999, "browser_download_url": "https://github.com/huge.cia"},
      {"name": "Devil-3Ds.CIA", "size": 17798080, "browser_download_url": "https:\/\/github.com\/Karolynaz\/devil-3ds\/releases\/download\/v3.31\/devil-3ds.cia"},
      {"name": "devil-3ds.3dsx", "size": 19205480, "browser_download_url": "https://github.com/Karolynaz/devil-3ds/releases/download/v3.31/devil-3ds.3dsx"}
    ]
  })";
  auto cia = CtrJsonReleaseAsset(releaseJson, ".cia");
  assert(cia && cia->name == "Devil-3Ds.CIA" && cia->size == 17798080);
  assert(cia->url == "https://github.com/Karolynaz/devil-3ds/releases/download/v3.31/devil-3ds.cia");
  auto dsx = CtrJsonReleaseAsset(releaseJson, ".3dsx");
  assert(dsx && dsx->name == "devil-3ds.3dsx" && dsx->size == 19205480);

  // Nested author.assets must be ignored when top-level has no matching assets; HTTP/oversize rejected.
  assert(!CtrJsonReleaseAsset(R"({"author":{"assets":[{"name":"devil-3ds.cia","size":100,"browser_download_url":"https://ok/a.cia"}]}})", ".cia"));
  assert(!CtrJsonReleaseAsset(R"({"assets":[{"name":"devil-3ds.cia","size":100,"browser_download_url":"http://insecure/a.cia"}]})", ".cia"));
  assert(!CtrJsonReleaseAsset(R"({"assets":[{"name":"devil-3ds.cia","size":0,"browser_download_url":"https://ok/a.cia"}]})", ".cia"));
  assert(!CtrJsonReleaseAsset(R"({"assets":[{"name":"devil-3ds.cia","size":67108865,"browser_download_url":"https://ok/a.cia"}]})", ".cia"));
  auto fallbackCia = CtrJsonReleaseAsset(R"({"assets":[{"name":"custom-build.cia","size":512,"browser_download_url":"https://ok/custom.cia"}]})", ".cia");
  assert(fallbackCia && fallbackCia->name == "custom-build.cia" && fallbackCia->size == 512);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'test.cpp'
    exe = Path(tmp) / 'test'
    source.write_text(TEST)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-I'+str(ROOT/'Source'), '-I'+str(ROOT/'3rdParty/jsmn'), str(source), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: release parser handles nested, large and malformed responses')
