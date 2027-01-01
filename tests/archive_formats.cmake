# Self-contained, silent samples. Keep them out of the player and don't
# require an installed archiver, FFmpeg, Python or a local music library.
set(samples "${CMAKE_CURRENT_BINARY_DIR}/archive-samples")
file(ARCHIVE_EXTRACT INPUT "${CMAKE_CURRENT_LIST_DIR}/archive_samples.tar.xz" DESTINATION "${samples}")

function(check_samples count)
    execute_process(COMMAND "${PROBE}" --expect "${count}" ${ARGN}
        WORKING_DIRECTORY "${samples}" COMMAND_ERROR_IS_FATAL ANY)
endfunction()

# Specify the complete inventory, including the expected track count. Missing
# files and partially read albums must fail even if other samples still work.
check_samples(1
    sample.wav.gz sample.wav.bz2 sample.wav.xz sample.wav.lzma sample.wav.lzma86
    sample.wav.zst sample.wav.Z sample.wav.b64
    audio.ar audio.cab audio.cpio audio.cpio.gz audio.cpio.xz audio.cpio.zst
    audio.wim testg.rpm testx.rpm
    disc.iso disc.img disk.fat disk.img disk.mbr partition.img partition.vhd flat.vhd song.flv
    music.7z.001 split.wav.001 split.zip.001
    zip.zip zip.zipx zip.jar zip.apk zip.appx zip.ipa zip.xpi zip.cbz zip.docx zip.epub
    legacy-deflated.zip legacy-named.gz legacy-song.wav.gz legacy-stored.rar legacy-stored5.rar)
check_samples(2
    album.ova album.tar.bz2 album.tar.gz album.tar.lzma album.tar.xz album.tar.zst
    album.taz album.tbz2 album.tgz album.tlz album.txz album.tzst audio.deb
    legacy-Album.tar legacy-Album.tar.gz legacy-Book.TGZ legacy-common.zip legacy-solid.7z)
check_samples(4 legacy-more.zip)
