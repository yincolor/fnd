# bash completion for fnd
_fnd() {
    local cur prev opts
    COMPREPLY=()
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"
    opts="--mode --no-hidden --ignore --no-ignore --parallel-exec --batch-size -H --hidden -I --no-ignore -u --unrestricted -g --glob -F --fixed-strings \
-e --extension -E --exclude -t --type -d --max-depth --min-depth -p --full-path \
-a --absolute-path -L --follow -i --ignore-case -s --case-sensitive -0 --print0 \
-j --threads -c --color -S --size --max-results --owner --and --prune \
--one-file-system --strip-cwd-prefix -x --exec -X --exec-batch --batch-size \
--changed-within --changed-before --newer --older --ignore-file \
--no-global-ignore-file --no-require-git --no-ignore-parent -q --quiet --stats \
-name -iname -path -ipath -type -size -mtime -mmin -perm -empty -newer -newermt \
-links -inum -samefile -prune -delete -quit -printf -ls -exec -execdir -print \
-print0 -xdev -mount -depth -files0-from -fprint -fprint0 -fprintf -newerXY \
--format -l --list-details --hyperlink --hyperlinks --help --version"
    case "$prev" in
        -j|--threads|--max-depth|-d|--min-depth|--max-results|--batch-size)
            COMPREPLY=( $(compgen -W "1 2 4 8 16" -- "$cur") ); return 0 ;;
        -c|--color)
            COMPREPLY=( $(compgen -W "auto always never" -- "$cur") ); return 0 ;;
        --mode)
            COMPREPLY=( $(compgen -W "fd find" -- "$cur") ); return 0 ;;
        -t|--type)
            COMPREPLY=( $(compgen -W "f d l x e s p b c" -- "$cur") ); return 0 ;;
        --strip-cwd-prefix|--hyperlink|--hyperlinks)
            COMPREPLY=( $(compgen -W "auto always never" -- "$cur") ); return 0 ;;
        -e|--extension)
            COMPREPLY=( $(compgen -f -- "$cur") ); return 0 ;;
        -x|--exec|-X|--exec-batch)
            COMPREPLY=( $(compgen -c -- "$cur") ); return 0 ;;
    esac
    if [[ "$cur" == -* ]]; then
        COMPREPLY=( $(compgen -W "$opts" -- "$cur") )
    else
        COMPREPLY=( $(compgen -f -- "$cur") )
    fi
}
complete -F _fnd fnd
