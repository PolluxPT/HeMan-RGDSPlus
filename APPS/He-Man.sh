#!/bin/sh
HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
exec /bin/sh "$HERE/HeMan_RGDSPlus/launch.sh"
