// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// The only place for the version. The installer reads it from Tonewire.exe.
#pragma once
#define TONEWIRE_VERSION 2, 7, 0, 0
#define TONEWIRE_VERSION_TEXT "2.7.0"
#ifndef TONEWIRE_BUILD  // build.cmd names the commit it was built from
#define TONEWIRE_BUILD "local"
#endif
