# libgme overlay port

The vcpkg registry `libgme` port downloads Game Music Emu 0.6.3 from
Bitbucket (`mpyne/game-music-emu`), whose download endpoint now returns
HTTP 410 Gone, breaking fresh Windows builds and Windows CI.

Game Music Emu moved to GitHub (`libgme/game-music-emu`). This overlay is
the registry port with only the download changed to the GitHub 0.6.3
release tarball (`libgme-0.6.3-src.tar.gz`, SHA512 pinned in
`portfile.cmake`). The registry patches apply unchanged — verified by
applying all three to the GitHub tarball and building it with the port's
SPC+VGM options.

Drop this overlay once the registry port moves to GitHub.
