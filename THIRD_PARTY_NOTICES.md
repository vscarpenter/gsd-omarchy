# Third-party notices

## The Omarchy app templates

GSD was started from the templates Omarchy's own apps share, which come from
[Omacut](https://github.com/omacom/omacut),
[Monologue](https://github.com/omacom/monologue) and the other Omarchy apps.
`bin/build`, `bin/test`, `src/translator.h` and `src/translator.cpp` are the
templates' own, and `CMakeLists.txt`, `src/main.cpp`, `src/theme.h`,
`src/theme.cpp`, `.github/workflows/test.yml` and the first tests grew from
the templates' starter. The templates are under the MIT license, Copyright (c)
David Heinemeier Hansson, which is the license GSD is under too; its text is
in `LICENSE`, and below.

## Omacut

`src/portalfilepicker.h` and `src/portalfilepicker.cpp` are adapted from
[Omacut](https://github.com/omacom/omacut)'s files of the same names. The
request handling is Omacut's; the dialogs it asks for were changed from video
files to GSD backups.

```
MIT License

Copyright (c) 2026 David Heinemeier Hansson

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
