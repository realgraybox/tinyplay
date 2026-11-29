#!/bin/sh

# Check if the input file is provided
if [ -z "$1" ]; then
    echo "Usage: $0 <input_mp3_file>"
    exit 1
fi

# Input MP3 file
input_file="$1"

# Check if the input file exists
if [ ! -f "$input_file" ]; then
    echo "Error: The file '$input_file' does not exist."
    exit 1
fi

# Extract filename without extension
filename=$(basename -- "$input_file")
extension="${filename##*.}"
filename_no_ext="${filename%.*}"

# Output directory for generated files
output_dir="${filename_no_ext}_variants"
mkdir -p "$output_dir"

echo "Generating MP3 variants for '$input_file'..."

# 1. **MPEG Versions**
echo "  Generating MPEG-1 (default) version..."
ffmpeg -i "$input_file" -codec:a libmp3lame -ar 44100 -b:a 128k -qscale:a 2 "$output_dir/${filename_no_ext}_mpeg1.mp3"

#echo "  Generating MPEG-2 version..."
#ffmpeg -i "$input_file" -codec:a libmp3lame -profile:a mpeg2 -qscale:a 2 "$output_dir/${filename_no_ext}_mpeg2.mp3"

#echo "  Generating MPEG-2.5 version..."
#ffmpeg -i "$input_file" -codec:a libmp3lame -profile:a mpeg25 -qscale:a 2 "$output_dir/${filename_no_ext}_mpeg25.mp3"

# 2. **Bitrates**
for bitrate in 32k 128k 192k 256k 320k; do
    echo "  Generating $bitrate version..."
    ffmpeg -i "$input_file" -codec:a libmp3lame -b:a "$bitrate" "$output_dir/${filename_no_ext}_${bitrate}.mp3"
done

# 3. **Channel Settings**
echo "  Generating Mono version..."
ffmpeg -i "$input_file" -codec:a libmp3lame -ac 1 "$output_dir/${filename_no_ext}_mono.mp3"

echo "  Generating Stereo version..."
ffmpeg -i "$input_file" -codec:a libmp3lame -ac 2 "$output_dir/${filename_no_ext}_stereo.mp3"

echo "  Generating Joint Stereo version..."
ffmpeg -i "$input_file" -codec:a libmp3lame -ac 2 -joint_stereo 1 "$output_dir/${filename_no_ext}_joint_stereo.mp3"

echo "  Generating Dual Channel version..."
ffmpeg -i "$input_file" -codec:a libmp3lame -ac 2 -dual_mono 1 "$output_dir/${filename_no_ext}_dual_channel.mp3"

# 4. **Sample Rates**
for sample_rate in 32000 44100 48000; do
    echo "  Generating ${sample_rate}Hz version..."
    ffmpeg -i "$input_file" -codec:a libmp3lame -ar "$sample_rate" "$output_dir/${filename_no_ext}_${sample_rate}Hz.mp3"
done

# 5. **VBR (Variable Bitrate)**
for vbr in 8 4 2; do
    echo "  Generating VBR Quality ${vbr} version..."
    ffmpeg -i "$input_file" -codec:a libmp3lame -qscale:a "$vbr" "$output_dir/${filename_no_ext}_vbr_quality${vbr}.mp3"
done

# 6. **ID3 Metadata**
echo "  Generating MP3 with Metadata..."
ffmpeg -i "$input_file" -codec:a libmp3lame -b:a 192k -metadata title="Generated Song" -metadata artist="Test Artist" "$output_dir/${filename_no_ext}_with_metadata.mp3"

# Done
echo "All variants generated successfully! Check the '$output_dir' directory."
