# recorder8 licence and acknowledgements

[Community code licence and earlier grants](COMMUNITY.md)

## Existing Terms and Credits

SPDX-License-Identifier: GPL-2.0-or-later

Trinity Labs licenses its original code in this repository under the GNU General Public License as published by the Free Software Foundation, either version 2 or (at your option) any later version. It is distributed without warranty. File-specific notices apply to the material they identify. Third-party code, linked libraries, artwork, recordings, models and prebuilt components retain their respective terms. [Full GPL version 2](GPL-2.0.txt)

## Dependencies and credits

The recorder core and tests can build independently. The standalone and plugin targets use JUCE, and MP3 export can invoke LAME. [Build targets](../CMakeLists.txt)

Raw Material Software and the JUCE contributors supply the native audio framework. Artemis OS builds against JUCE 7.0.12. See the pinned GPLv3, ISC and commercial terms, and its bundled codecs and plugin SDKs carry additional notices. Preserve the terms for the modules and formats compiled into each binary. [JUCE 7.0.12 notices](https://github.com/juce-framework/JUCE/blob/7.0.12/LICENSE.md)
