#include "navidrome.h"
#include "lyrics.h"
#include "archive_source.h"
#include "pcm_reader.h"
#include <array>
#include <format>
#include <iostream>

namespace fs=std::filesystem;
namespace nd=navidrome;

void require(bool ok,const char* what) {
    if (!ok) throw std::runtime_error(what);
}

void playlist() {
    const nd::Connection account{L"https://EXAMPLE.org/library/",L"alice",L"fictional password"};
    const auto origin=nd::origin(account);
    require(origin.size()==74 && origin==nd::origin({L"https://example.org:443/library",L"alice",L"changed"}) &&
            origin!=nd::origin({account.url,L"bob",account.secret}) &&
            origin!=nd::origin({L"https://example.org/other",account.user,account.secret}) &&
            nd::origin({account.url,{},L"first"})!=nd::origin({account.url,{},L"second"}),"account isolation");
    nd::Entry entry{nd::Kind::song,L"Case+/中文",L"歌名",L"歌手",L"远程专辑",{},L"mp3"};
    const auto path=nd::reference(origin,entry);
    entry.id=L"case+/中文";
    const auto other=nd::reference(origin,entry);
    require(nd::validReference(path) && !samePath(path,other) && path.native().find(account.user)==std::wstring::npos &&
            path.native().find(account.secret)==std::wstring::npos,"case-sensitive server IDs, no credentials");
    entry.suffix=L"../mp3";
    require(nd::reference(origin,entry).empty() && !nd::validReference(origin+L"\\..\\fake.mp3") &&
            !nd::validReference(origin+L"\\abc.mp3") && !nd::validReference(origin+L"\\11.mp3?x"),"reject malformed references");
    try {
        nd::openStream({account.url,L"bob",account.secret},path,{});
        require(false,"wrong account accepted");
    } catch (const winrt::hresult_error& ex) {
        require(ex.code()==HRESULT_FROM_WIN32(ERROR_NOT_CONNECTED),"wrong account rejected before network");
    }
    Track song{path,entry.title,entry.artist,123.5};
    song.setAlbum(entry.album);
    song.info={12345,320000,44100,2,16};
    Track next=song;
    next.path=other;
    next.title=L"第二首";
    Library lib;
    auto& list=lib.create(L"混合专辑");
    list.manualOrder=true;
    require(list.appendRemote({song,next,song})==0 && list.size()==2 && list.items.front().direct,"album deduplication");
    const auto local=fs::temp_directory_path()/L"local.wav";
    list.append({local});
    require(list.size()==3 && list.sources().front().remoteTitle==song.title,"mixed remote and local sources");
    Snapshot snapshot;
    snapshot.files[local]={1,1234};
    list.reconcile(snapshot);
    require(!list.items.front().unavailable && list.items.front().cached,"local rescan preserves remote entries");
    ImportFilter filter;
    filter.blocked=ImportFilter::type(path);
    list.setFormats(filter);
    require(list.size()==1 && list.filteredOut.size()==2 && list.appendRemote({song})<0 && lib.hasRemote(),
            "album format filter applies to remote entries");
    const auto file=fs::temp_directory_path()/std::format(L"MyMusic-online-{}-{}.playlist",GetCurrentProcessId(),GetTickCount64());
    require(!fs::exists(file) && lib.save(file),"save mixed playlist");
    Library restored;
    require(restored.load(file) && restored.hasRemote() && restored.groups.front().filteredOut.size()==2,"hidden entries survive restart");
    fs::remove(file);
    auto& group=restored.groups.front();
    group.setFormats({});
    const auto& first=group.items.front();
    require(group.size()==3 && first.nameView()==song.title && first.artist==song.artist &&
            first.hasAlbum() && *first.album==entry.album && first.info.bytes==12345 && first.duration==123.5 &&
            first.access==TrackAccess::cacheOnly && first.path==path && !group.needsDetails(first,true),"remote metadata");
    auto sources=group.sources();
    sources.erase(sources.begin());
    group.editSources(sources);
    require(group.size()==2 && group.items.front().path==other,"remove one remote source");
    restored.remove(group.id);
    require(!restored.hasRemote(),"remove remote album");

    const nd::Connection second{account.url,L"bob",account.secret};
    auto different=song;
    entry.id=L"Case+/中文";
    entry.suffix=L"mp3";
    different.path=nd::reference(nd::origin(second),entry);
    Library covers;
    covers.create(L"A").appendRemote({song});
    covers.create(L"B").appendRemote({song});
    covers.create(L"C").appendRemote({different});
    covers.linkCovers();
    auto& original=covers.groups.front().items.front();
    covers.rememberCover(original,std::string(64,'a'));
    require(original.coverId && original.coverId==covers.groups[1].items.front().coverId &&
            !covers.groups[2].items.front().coverId,"share art for the same remote track only");
    require(nd::coverArt(second,path,{}).empty() && nd::songLyrics(second,path,{}).lines.empty(),
            "wrong account cannot request art or lyrics");

    const auto artist=nd::collectionKey(origin,nd::Kind::artist,L"1",L"same");
    const auto album=nd::collectionKey(origin,nd::Kind::album,L"1",L"same");
    const auto library=nd::collectionKey(origin,nd::Kind::albums,L"",L"same");
    require(artist.size()==64 && artist!=album && artist!=library && album!=library &&
            artist!=nd::collectionKey(origin,nd::Kind::artist,L"2",L"same") &&
            artist!=nd::collectionKey(nd::origin(second),nd::Kind::artist,L"1",L"same"),
            "collection identities are scoped by type, library and account");
    Library named;
    named.create(L"同名").catalogKey=artist;
    named.create(L"同名").catalogKey=album;
    named.create(L"同名").catalogKey=library;
    for (auto& collection:named.groups) collection.appendRemote({song});
    require(named.save(file),"save remote collections");
    Library copy;
    require(copy.load(file) && copy.groups.size()==3 && copy.groups[0].catalogKey==artist &&
            copy.groups[1].catalogKey==album && copy.groups[2].catalogKey==library,
            "separate same-name collections persist with overlapping songs");
    fs::remove(file);
}

// Opt-in real Navidrome fixture. A 3-minute stereo WAV contains one
// nonzero PCM sample at exactly 150 seconds and otherwise digital silence.
void ranges(const fs::path& profile) {
    nd::Connection connection;
    require(nd::load(profile,connection) && connection.url==L"http://127.0.0.1:4534","isolated range test profile");
    nd::Location songs{nd::Kind::songs};
    nd::Page page;
    for (int i=0;i<80 && page.rows.empty();++i) {
        page=nd::browse(connection,songs,{});
        if (page.rows.empty()) Sleep(250);
    }
    require(page.rows.size()==1 && page.rows.front().suffix==L"wav","one range test WAV");
    const auto path=nd::reference(nd::origin(connection),page.rows.front());
    const auto before=archives::cacheInfo();
    std::stop_source cancel;
    auto remote=nd::openStream(connection,path,cancel.get_token());
    require(remote.size==44+180*44100*4,"raw WAV length");
    media_file::File stream(path,cancel.get_token(),remote);
    DWORD got{};
    uint16_t marker{};
    const auto offset=44+150*44100*4;
    require(media_file::readAt(stream,offset,&marker,2,got) && got==2 && marker==16384,"direct seek to marker");
    require(archives::cacheInfo().loaded-before.loaded==archives::pageSize,"cold seek loaded only the target page");
    require(media_file::readAt(stream,offset,&marker,2,got) && archives::cacheInfo().hits>before.hits,"cached reread");
    std::array<BYTE,48> header{};
    require(media_file::readAt(stream,0,header.data(),DWORD(header.size()),got) && got==header.size() &&
            !memcmp(header.data(),"RIFF",4),"read first page after a long forward seek");
    PcmReader audio(path,cancel.get_token(),remote);
    std::array<float,4096> samples{};
    require(audio.rate()==44100 && audio.channels()==2 && audio.read(samples,{}) && samples.front()==0,"decode first page");
    audio.seek(150);
    require(audio.read(samples,{}) && std::abs(samples.front()-.5f)<.001f,"decoded correct PCM after seek");
    const auto used=archives::cacheInfo();
    require(used.loaded-before.loaded<remote.size/4 && used.bytes<=archives::cacheLimit,"bounded, non-sequential reads");
    cancel.request_stop();
    require(!media_file::readAt(stream,0,header.data(),4,got) && !got,"cancelled cached read");
    std::cout<<"WAV bytes "<<remote.size<<", marker offset "<<offset<<", loaded "<<used.loaded-before.loaded
             <<", hits "<<used.hits-before.hits<<"\n";
}

int wmain(int argc,wchar_t** argv) {
    winrt::init_apartment();
    try {
        playlist();
        if (argc==2) ranges(argv[1]);
        std::cout<<"Navidrome playlist tests passed\n";
    } catch (const winrt::hresult_error& e) {
        std::cerr<<std::hex<<e.code().value<<'\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
