#!/bin/sh
# Makes the files for VITA_TRAINING_DATA of what a build with VITA_TRAINING wrote on the console:
#
#     unpack_training.sh <training.gcfn> <its build folder> <new folder>
#
# Needs VITASDK. The build folder has to be at the path where the build was made.
set -e
build=$(cd "$2" && pwd)
find "$build" -name '*.gcda' -delete
"$VITASDK/bin/arm-vita-eabi-gcov-tool" merge-stream "$1"
mkdir -p "$3"
target=$(cd "$3" && pwd)
cd "$build"
find . -name '*.gcda' | while read -r file; do
    mkdir -p "$target/$(dirname "$file")"
    mv "$file" "$target/$file"
done
echo "$(find "$target" -name '*.gcda' | wc -l) files in $target"
