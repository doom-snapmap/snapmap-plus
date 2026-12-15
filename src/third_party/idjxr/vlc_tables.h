/* Adapted from jxrlib adapthuff.c.
BSD 2-Clause License

Copyright (c) Microsoft Corp.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/
static const signed char code4[] = {
    4, 1, 1, 1, 2, 0, 3, 1, 3,
};
static const signed char code5[] = {
    5, 1, 1, 1, 2, 1, 3, 0, 4, 1, 4,
    5, 1, 1, 0, 3, 1, 3, 2, 3, 3, 3,
};
static const signed char delta5[] = {
    0, -1, 0, 1, 1,
};
static const signed char code6[] = {
    6, 1, 1, 0, 5, 1, 3, 1, 5, 1, 2, 1, 4,
    6, 1, 2, 0, 4, 2, 2, 1, 4, 3, 2, 1, 3,
    6, 0, 4, 1, 4, 1, 2, 2, 2, 3, 2, 1, 3,
    6, 0, 5, 1, 5, 1, 2, 1, 1, 1, 4, 1, 3,
};
static const signed char delta6[] = {
    -1, 1, 1, 1, 0, 1,
    -2, 0, 0, 2, 0, 0,
    -1, -1, 0, 1, -2, 0,
};
static const signed char code7[] = {
    7, 1, 2, 2, 2, 3, 2, 1, 3, 1, 4, 0, 5, 1, 5,
    7, 1, 1, 1, 2, 1, 3, 1, 4, 1, 5, 0, 6, 1, 6,
};
static const signed char delta7[] = {
    1, 0, -1, -1, -1, -1, -1,
};
static const signed char code8[] = {
    8, 2, 2, 1, 3, 1, 5, 1, 4, 3, 2, 2, 3, 0, 5, 3, 3,
    8, 1, 3, 2, 3, 1, 4, 3, 3, 4, 3, 5, 3, 0, 4, 3, 2,
};
static const signed char code9[] = {
    9, 2, 3, 0, 5, 2, 4, 1, 5, 2, 5, 1, 1, 3, 3, 3, 5, 3, 4,
    9, 1, 1, 1, 3, 2, 3, 1, 4, 1, 6, 3, 3, 1, 5, 0, 7, 1, 7,
};
static const signed char delta9[] = {
    2, 2, 1, 1, -1, -2, -2, -2, -3,
};
static const signed char code12[] = {
    12, 1, 5, 1, 6, 0, 7, 1, 7, 4, 5, 2, 3, 5, 5, 1, 1, 6, 5, 1, 4, 7, 5, 3, 3,
    12, 2, 4, 2, 5, 0, 6, 1, 6, 3, 4, 2, 3, 3, 5, 3, 2, 3, 3, 4, 3, 1, 5, 5, 3,
    12, 3, 2, 1, 3, 0, 7, 1, 7, 1, 5, 2, 3, 2, 7, 3, 3, 4, 3, 5, 3, 3, 7, 1, 4,
    12, 1, 3, 3, 2, 0, 7, 1, 5, 2, 5, 2, 3, 1, 7, 3, 3, 3, 5, 4, 3, 1, 6, 5, 3,
    12, 2, 3, 1, 1, 1, 7, 1, 4, 2, 7, 3, 3, 0, 8, 2, 4, 3, 7, 3, 4, 1, 8, 1, 5,
};
static const signed char delta12[] = {
    1, 1, 1, 1, 1, 0, 0, -1, 2, 1, 0, 0,
    2, 2, -1, -1, -1, 0, -2, -1, 0, 0, -2, -1,
    -1, 1, 0, 2, 0, 0, 0, 0, -2, 0, 1, 1,
    0, 1, 0, 1, -2, 0, -1, -1, -2, -1, -2, -2,
};
