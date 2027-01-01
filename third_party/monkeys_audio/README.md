Monkey's Audio 13.74
====================

The C++ sources are from Source/MACLib and Source/Shared in the
[official SDK](https://monkeysaudio.com/files/MAC_1374_SDK.zip).
The archive's SHA-256 is `F58A62E82105CE6488D95D9BEB53E8F6DD89E51A94E573BB759641A175445AD1`.
See [the BSD 3-Clause notice](../../docs/MonkeyAudio-LICENSE.txt).

MyMusic builds the static library locally. Shared/All.h guards the existing
WIN32_LEAN_AND_MEAN definition and disables DLL exports for static linking.
