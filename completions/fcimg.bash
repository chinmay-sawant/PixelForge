# bash completion for fcimg.
# Command list matches `fcimg --help` in tools/fcimg.c as read on
# 2026-12-28 (fcimg.c mtime 2026-12-28 00:52:02 +0530), including the
# video commands frame and transcode. Regenerate from --help when the
# command set changes. See completions/README.md.

_fcimg_file()
{
    local cur="${COMP_WORDS[COMP_CWORD]:-}"
    if declare -F _filedir >/dev/null 2>&1; then
        _filedir "$cur"
    else
        mapfile -t COMPREPLY < <(compgen -f -- "$cur")
    fi
}

_fcimg()
{
    local cur cmd
    cur="${COMP_WORDS[COMP_CWORD]:-}"
    cmd="${COMP_WORDS[1]:-}"

    if (( COMP_CWORD == 1 )); then
        local commands="info convert resize flip-h flip-v rotate90 rotate-90 rotate180 grayscale blur gaussian edge resample gain frame transcode version --help -h help"
        COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
        return 0
    fi

    case "$cmd" in
        version|--help|-h|help)
            COMPREPLY=()
            ;;
        info)
            if (( COMP_CWORD == 2 )); then
                _fcimg_file
            else
                COMPREPLY=()
            fi
            ;;
        convert|flip-h|flip-v|rotate90|rotate-90|rotate180|grayscale|edge|transcode)
            if (( COMP_CWORD == 2 || COMP_CWORD == 3 )); then
                _fcimg_file
            else
                COMPREPLY=()
            fi
            ;;
        resize)
            case "$COMP_CWORD" in
                2|3)
                    _fcimg_file
                    ;;
                6)
                    COMPREPLY=( $(compgen -W "nearest bilinear bicubic lanczos" -- "$cur") )
                    ;;
                *)
                    COMPREPLY=()
                    ;;
            esac
            ;;
        resample)
            case "$COMP_CWORD" in
                2|3)
                    _fcimg_file
                    ;;
                5)
                    COMPREPLY=( $(compgen -W "linear sinc" -- "$cur") )
                    ;;
                *)
                    COMPREPLY=()
                    ;;
            esac
            ;;
        blur|gaussian|gain|frame)
            if (( COMP_CWORD == 2 || COMP_CWORD == 3 )); then
                _fcimg_file
            else
                COMPREPLY=()
            fi
            ;;
        *)
            COMPREPLY=()
            ;;
    esac
    return 0
}

complete -F _fcimg fcimg
