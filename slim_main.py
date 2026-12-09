#!/usr/bin/env python3
"""flowerzzz slim — one entry point for the compiler, formatter and search.

This file exists only to give PyInstaller a single main(). It adds no language
features and changes none of the existing code: it forwards argv to the same
main() the shell launcher would have reached, so behaviour is identical.

    fz FILE ...        -> flowerzzz.main()   (compile, run, emit C)
    fz fmt ...         -> fzfmt.main()       (also reached via flowerzzz.main)
    fz search ...      -> fzsearch.main()    (the one the bash launcher owns)
"""
import sys


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv

    if argv and argv[0] == 'search':
        import fzsearch
        return fzsearch.main(argv[1:])

    import flowerzzz
    sys.argv = ['fz'] + argv
    return flowerzzz.main()


if __name__ == '__main__':
    sys.exit(main())
