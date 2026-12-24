#include "library.h"
#include <winrt/base.h>
#include <iostream>
#include <set>

namespace fs=std::filesystem;

// Create a separate staged playlist. The editor or installer can verify
// and atomically replace the original after the player has closed.
int wmain(int argc,wchar_t** argv) {
    if (argc!=3) {
        std::cerr<<"migrate_covers <source playlist> <new playlist>\n";
        return 2;
    }
    winrt::init_apartment();
    const auto src=fs::absolute(argv[1]),dest=fs::absolute(argv[2]);
    if (!fs::is_regular_file(src) || fs::exists(dest)) return 2;
    Library original;
    const auto before=fileStamp(src);
    original.load(src);
    size_t tracks=0,images=0;
    auto count=[&](const Playlist& list) {
        for (const auto& t:list.items) {
            ++tracks;
            if (t.storedCover.length || !t.coverKey.empty()) ++images;
        }
    };
    count(original.singles);
    for (const auto& group:original.groups) count(group);
    if (!tracks || !original.hasInlineCovers() || !original.save(dest)) {
        std::cerr<<"No inline covers or conversion failed. Source unchanged.\n";
        return 1;
    }
    Library check;
    check.load(dest);
    std::set<std::string> keys;
    size_t verified=0;
    auto compare=[&](const Playlist& a,const Playlist& b) {
        if (a.size()!=b.size() || a.name!=b.name || a.current!=b.current) return false;
        for (size_t i=0;i<a.items.size();++i) {
            const auto& t=a.items[i];
            const auto& u=b.items[i];
            if (t.path!=u.path || t.coverKey!=u.coverKey || t.level!=u.level || t.modified!=u.modified) return false;
            if (u.coverKey.empty()) continue;
            if (keys.insert(u.coverKey).second && check.coverFor(u).empty()) return false;
            ++verified;
        }
        return true;
    };
    if (check.hasInlineCovers() || original.groups.size()!=check.groups.size() ||
        !compare(original.singles,check.singles)) return 1;
    for (size_t i=0;i<original.groups.size();++i)
        if (!compare(original.groups[i],check.groups[i])) return 1;
    if (fileStamp(src)!=before || verified!=images) return 1;
    std::cout<<"Tracks="<<tracks<<" cover references="<<images<<" unique JPEGs="<<keys.size()
             <<" original bytes="<<before.bytes<<" staged bytes="<<fs::file_size(dest)<<'\n';
    winrt::uninit_apartment();
}
