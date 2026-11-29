#!/bin/sh

# Check if the directory is provided
if [ -z "$1" ]; then
    echo "Usage: $0 <directory_with_mp3_files>"
    exit 1
fi

# Directory containing the MP3 files to test
input_dir="$1"

# Check if the directory exists
if [ ! -d "$input_dir" ]; then
    echo "Error: The directory '$input_dir' does not exist."
    exit 1
fi

# mp3play next to this script's folder, or $MP3PLAY
MP3PLAY=${MP3PLAY:-$(dirname "$0")/../mp3play}

# Decode the whole file without playing it (-p to /dev/null)
test_mp3_file() {
    file="$1"

    if "$MP3PLAY" -q -p "$file" > /dev/null; then
        echo "[SUCCESS] $file is valid."
    else
        echo "[FAILURE] $file is not valid."
    fi
}

# Loop through all MP3 files in the specified directory
echo "Testing MP3 files in directory '$input_dir'..."

for file in "$input_dir"/*.mp3; do
    # Check if file exists and is an MP3 file
    if [ -f "$file" ]; then
        test_mp3_file "$file"
    else
        echo "[SKIPPED] No MP3 files found in '$input_dir'."
        break
    fi
done

echo "Test complete."
