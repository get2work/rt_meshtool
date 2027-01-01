# Work of others

## In the program now

| Part | Licence | Use |
|---|---|---|
| [FlashGUI](https://github.com/get2work/flashgui), Copyright (c) 2026 kace | MIT | draws the window |
| [stb_image](https://github.com/nothings/stb) 2.30 by Sean Barrett, inside FlashGUI | MIT or public domain | reads pictures |
| [DirectX-Headers](https://github.com/microsoft/DirectX-Headers), Copyright (c) Microsoft Corporation | MIT | needed to build FlashGUI |
| [ooz](https://github.com/powzix/ooz), Copyright (C) 2016 Powzix | GPL-3.0-or-later | unpacking the game's files, written anew after its `kraken.cpp` |
| [AnimeStudio](https://github.com/Escartem/AnimeStudio), Copyright (c) 2016 Radu, 2016-2020 Perfare, 2022-2024 Razmoth, 2024-2026 Escartem | MIT | constants and the order of fields for reading the game's files |
| [DirectXTex](https://github.com/microsoft/DirectXTex), Copyright (c) Microsoft Corporation | MIT | tables for BC7 textures |
| [miniz](https://github.com/richgel999/miniz) 3.1.2, Copyright 2013-2014 RAD Game Tools and Valve Software, 2010-2014 Rich Geldreich and Tenacious Software LLC | MIT | reads zip files |
| [CityHash](https://github.com/google/cityhash), Copyright (c) 2011 Google, Inc. | MIT | `CityHash64`, written anew in `pack_hash.cpp`: the game names its packages with it |
| [BLAKE3](https://github.com/BLAKE3-team/BLAKE3) by the BLAKE3 team | CC0-1.0 or Apache-2.0, used here under CC0-1.0 | the hash of the parts of a package, written anew in `pack_hash.cpp` after its reference implementation |
| [libarchive](https://github.com/libarchive/libarchive) 3.8.9 by Tim Kientzle and others | BSD-2-Clause, its BLAKE2 files CC0-1.0 | reads 7z and rar files. There is no code of UnRAR in it |
| [liblzma](https://github.com/tukaani-project/xz) 5.6.3, Copyright (C) The XZ Utils authors and contributors | 0BSD | unpacking for libarchive |
| [bzip2](https://sourceware.org/bzip2/) 1.0.8, Copyright (C) 1996-2019 Julian R Seward | bzip2 license | unpacking for libarchive |
| [zlib](https://github.com/madler/zlib) 1.3.1, Copyright (C) 1995-2022 Jean-loup Gailly and Mark Adler | zlib license | unpacking for libarchive |

## MIT License

For these parts:

- FlashGUI: Copyright (c) 2026 kace
- DirectX-Headers and DirectXTex: Copyright (c) Microsoft Corporation
- stb_image: Copyright (c) 2017 Sean Barrett
- AnimeStudio: Copyright (c) 2016 Radu, Copyright (c) 2016-2020 Perfare, Copyright (c) 2022-2024 Razmoth, Copyright (c) 2024-2026 Escartem
- CityHash: Copyright (c) 2011 Google, Inc.
- miniz: Copyright 2013-2014 RAD Game Tools and Valve Software, Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC. All Rights Reserved.

```
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## BSD 2-Clause License

For libarchive: Copyright (c) 2003-2018 Tim Kientzle, its 7z reader Copyright (c) 2011 Michihiro NAKAJIMA, its rar readers Copyright (c) 2018 Grzegorz Antoniak and Copyright (c) 2011 Andres Mejia. All rights reserved.

```
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer
   in this position and unchanged.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR(S) ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR(S) BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## bzip2 License

For bzip2: Copyright (C) 1996-2019 Julian R Seward. All rights reserved.

```
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

2. The origin of this software must not be misrepresented; you must
   not claim that you wrote the original software.  If you use this
   software in a product, an acknowledgment in the product
   documentation would be appreciated but is not required.

3. Altered source versions must be plainly marked as such, and must
   not be misrepresented as being the original software.

4. The name of the author may not be used to endorse or promote
   products derived from this software without specific prior written
   permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## zlib License

For zlib: Copyright (C) 1995-2022 Jean-loup Gailly and Mark Adler.

```
This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```
