/* ROM files by CRC-32 (see romset.h). The parts are the ones translate.load, sound.load_sound and samples.py read. */
#include "romset.h"

#include "miniz.h"
#include "platform.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <vector>
#include <cstdint>

namespace nbbm {

namespace {

struct Part { const char *name; uint32_t crc, size; };
/* main program: low/high byte lanes of two 512 KiB pairs */
const Part code_parts[2][2] = {
    { { "a1_-l0-c.ic31", 0x3d6d70ae, 262144 }, { "a1_-h0-c.ic34", 0x5c4a1e3f, 262144 } },
    { { "a1_-l1-.ic32", 0x116d9bcc, 262144 }, { "a1_-h1-.ic33", 0x3ce2aab5, 262144 } },
};
const Part gfx_parts[] = {
    { "lh534k0c.ic9", 0x314a0c6d, 524288 }, { "lh534k0e.ic10", 0xdc31675b, 524288 },
    { "lh534k0f.ic11", 0xe15d8bfb, 524288 }, { "lh534k0g.ic12", 0x888d71a3, 524288 },
    { "lh538393.ic42", 0x26cdd224, 1048576 }, { "lh538394.ic43", 0x4bbe94fa, 1048576 },
    { "lh538395.ic44", 0x2a533b5e, 1048576 }, { "lh538396.ic45", 0x863a66fa, 1048576 },
};
const Part sound_parts[2] = { { "a1_-sl0-.ic17", 0xb26d54fc, 65536 }, { "a1_-sh0-.ic14", 0xb7fae3e6, 65536 } };
const Part pcm_part = { "lh534k0k.ic8", 0x735e6380, 524288 };

struct Found { std::string zip; unsigned index; };

std::vector<std::string> zips(const std::string &folder)
{
    std::vector<std::string> v;
    DIR *d = opendir(folder.c_str());
    if (!d) return v;
    while (dirent *e = readdir(d)) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcasecmp(e->d_name + n - 4, ".zip") == 0) v.push_back(folder + "/" + e->d_name);
    }
    closedir(d);
    /* the parent set's name first, so its files win over copies elsewhere */
    std::sort(v.begin(), v.end(), [](const std::string &a, const std::string &b) {
        bool pa = a.size() >= 13 && a.compare(a.size() - 13, 13, "/nbbatman.zip") == 0;
        bool pb = b.size() >= 13 && b.compare(b.size() - 13, 13, "/nbbatman.zip") == 0;
        return pa != pb ? pa : a < b;
    });
    return v;
}

/* every needed part: where it is */
struct Index {
    std::vector<std::pair<const Part *, Found>> found;
    std::vector<const Part *> missing;
};

std::vector<const Part *> all_parts()
{
    std::vector<const Part *> v;
    for (auto &pair : code_parts) for (auto &p : pair) if (p.name) v.push_back(&p);
    for (auto &p : gfx_parts) v.push_back(&p);
    for (auto &p : sound_parts) v.push_back(&p);
    v.push_back(&pcm_part);
    return v;
}

Index index_folder(const std::string &folder)
{
    Index ix;
    auto parts = all_parts();
    std::vector<bool> have(parts.size());
    for (auto &z : zips(folder)) {
        mz_zip_archive a{};
        if (!mz_zip_reader_init_file(&a, z.c_str(), 0)) continue;
        unsigned n = mz_zip_reader_get_num_files(&a);
        for (unsigned i = 0; i < n; i++) {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&a, i, &st)) continue;
            for (size_t k = 0; k < parts.size(); k++)
                if (!have[k] && st.m_crc32 == parts[k]->crc && st.m_uncomp_size == parts[k]->size) {
                    have[k] = true;
                    ix.found.push_back({ parts[k], { z, i } });
                }
        }
        mz_zip_reader_end(&a);
    }
    for (size_t k = 0; k < parts.size(); k++) if (!have[k]) ix.missing.push_back(parts[k]);
    return ix;
}

bool extract(const Index &ix, const Part *p, std::vector<uint8_t> &out, std::string &err)
{
    for (auto &f : ix.found) {
        if (f.first != p) continue;
        mz_zip_archive a{};
        if (!mz_zip_reader_init_file(&a, f.second.zip.c_str(), 0)) break;
        out.assign(p->size, 0);
        /* miniz checks the CRC-32 while extracting */
        bool ok = mz_zip_reader_extract_to_mem(&a, f.second.index, out.data(), out.size(), 0);
        mz_zip_reader_end(&a);
        if (ok) return true;
        break;
    }
    err = std::string("cannot read ") + p->name;
    return false;
}

} // namespace

std::string romset_status(const std::string &folder)
{
    if (folder.empty()) return "NOT SET";
    if (zips(folder).empty()) return "NO ZIP FILES";
    Index ix = index_folder(folder);
    if (ix.missing.empty()) return "FOUND";
    return "MISSING " + std::to_string(ix.missing.size()) + " FILE" + (ix.missing.size() > 1 ? "S" : "");
}

std::string write_romset(const std::string &folder, const std::string &out_zip)
{
    Index ix = index_folder(folder);
    if (!ix.missing.empty()) {
        std::string e = "missing " + std::string(ix.missing[0]->name);
        if (ix.missing.size() > 1) e += " and " + std::to_string(ix.missing.size() - 1) + " more";
        return e;
    }
    std::string tmp = out_zip + ".tmp", error;
    remove(tmp.c_str());
    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, tmp.c_str(), 0)) return "cannot create " + out_zip;
    std::vector<uint8_t> data;
    for (const Part *p : all_parts()) {
        if (!extract(ix, p, data, error)) break;
        /* stored, not compressed: the file is only read once by the translator */
        if (!mz_zip_writer_add_mem(&z, p->name, data.data(), data.size(), MZ_NO_COMPRESSION)) {
            error = "cannot write " + out_zip;
            break;
        }
    }
    bool ok = error.empty() && mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    if (!ok) { remove(tmp.c_str()); return error.empty() ? "cannot write " + out_zip : error; }
    if (plat_rename(tmp.c_str(), out_zip.c_str())) return "cannot write " + out_zip;
    return "";
}

} // namespace nbbm
