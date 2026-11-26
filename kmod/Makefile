# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# kbuild file for the HOT kernel module (docs/10-kernel-time.md).
# Invoked by the root Makefile's `make kmod` target as
#   make -C $(KDIR) M=$(CURDIR)/kmod modules
#
# kbuild's composite-module rule (-y lists) forbids a part sharing the
# module's name, and the docs/10 file names are normative, so this is
# a single-object module: hot_time.c (the wrapper) includes
# hot_time_core.c (the testable core) into one translation unit.
# The core stays a standalone TU everywhere it is proven -- the T17
# rig (tests/test_kmod.c) and the clang-tidy list both compile it
# directly.

obj-m := hot_time.o

ccflags-y += -I$(src)/../include
