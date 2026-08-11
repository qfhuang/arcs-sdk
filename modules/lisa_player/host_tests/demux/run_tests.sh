#!/bin/sh
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
player_dir=$(CDPATH= cd -- "$script_dir/../.." && pwd)
sdk_dir=$(CDPATH= cd -- "$player_dir/../.." && pwd)
build_dir=${TMPDIR:-/tmp}/lisa-demux-seek-host-tests
cc=${CC:-cc}

mkdir -p "$build_dir"
"$cc" -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter \
	-ffunction-sections -fdata-sections \
	-I"$script_dir/include" \
	-I"$player_dir" \
	-I"$player_dir/avformat" \
	-I"$player_dir/include" \
	-I"$player_dir/schedule" \
	-I"$player_dir/stream" \
	-I"$player_dir/utils" \
	-I"$sdk_dir/system/os/inc" \
	"$script_dir/test_lisa_demux_seek_error.c" \
	"$player_dir/schedule/lisa_demux.c" \
	-Wl,--gc-sections \
	-o "$build_dir/test_lisa_demux_seek_error"
"$build_dir/test_lisa_demux_seek_error"
