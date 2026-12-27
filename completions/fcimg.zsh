#compdef fcimg
# zsh completion for fcimg.
# Command list matches `fcimg --help` in tools/fcimg.c as read on
# 2026-12-28 (fcimg.c mtime 2026-12-28 00:52:02 +0530), including the
# video commands frame and transcode. Regenerate from --help when the
# command set changes. See completions/README.md.

_fcimg_commands()
{
    local -a commands
    commands=(
        'info:show image, audio or video information'
        'convert:convert a file to another format'
        'resize:resize an image'
        'flip-h:flip an image horizontally'
        'flip-v:flip an image vertically'
        'rotate90:rotate an image 90 degrees clockwise'
        'rotate-90:rotate an image 90 degrees counter-clockwise'
        'rotate180:rotate an image 180 degrees'
        'grayscale:convert an image to grayscale'
        'blur:apply a box blur to an image'
        'gaussian:apply a Gaussian blur to an image'
        'edge:detect edges in an image'
        'resample:resample audio to a new rate'
        'gain:apply gain to audio'
        'frame:extract a frame from video as PNG'
        'transcode:transcode video to MJPEG AVI'
        'version:print version'
        '--help:print usage'
        '-h:print usage'
        'help:print usage'
    )
    _describe 'command' commands
}

_fcimg()
{
    local context state line
    typeset -A opt_args

    if (( CURRENT == 2 )); then
        _arguments '1:command:_fcimg_commands'
        return 0
    fi

    case "${words[2]}" in
        info)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:file:_files'
            ;;
        convert|flip-h|flip-v|rotate90|rotate-90|rotate180|grayscale|edge|transcode)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files'
            ;;
        resize)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:width:' \
                '5:height:' \
                '6:filter:(nearest bilinear bicubic lanczos)'
            ;;
        resample)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:rate:' \
                '5:method:(linear sinc)'
            ;;
        blur)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:radius:'
            ;;
        gaussian)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:sigma:'
            ;;
        gain)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:gain:'
            ;;
        frame)
            _arguments \
                '1:command:_fcimg_commands' \
                '2:input file:_files' \
                '3:output file:_files' \
                '4:timestamp_us:'
            ;;
        version|--help|-h|help)
            _arguments '1:command:_fcimg_commands'
            ;;
        *)
            _arguments '1:command:_fcimg_commands'
            ;;
    esac
}

_fcimg "$@"
