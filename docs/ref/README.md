# Reference documents (`docs/ref/`)

Datasheets and hardware manuals as plain text, so that register names and bit
fields can be grepped. Most are copyrighted, so git ignores everything here
except this file and `convert.sh`. Never commit the PDFs or the text.

## Adding a document

1. Put the PDF in `$GXEMUL_ASSETS/ref/` (see [`docs/assets.md`](../assets.md)),
   named `<chip-or-board>-<doc-number>.pdf`. Use lower case and no spaces, for
   example `<chip>-ds12345.pdf`.
2. Run `docs/ref/convert.sh`. It converts every PDF directly in that directory
   (not in subdirectories) with `pdftotext -layout`, and needs `pdftotext`
   from Poppler (`poppler-utils` on Debian and Ubuntu, `poppler` in Homebrew).

The text file keeps the name of the PDF: `<chip-or-board>-<doc-number>.txt`.
Running the script again replaces it. The script reports a PDF that can't be
read or has no text and exits with status 1; an older `.txt` for it is kept.
A scanned PDF has to go through OCR first.

Each git worktree has its own `docs/ref/`, so run the script once in each.

## Using them

```sh
grep -n -i 'interrupt mask' docs/ref/*.txt
```

`pdftotext` puts a form feed (`^L`) at the end of each page, so this prints the
PDF page of each match:

```sh
awk -v RS='\f' '/Interrupt Mask/ { print FILENAME ": page " FNR }' docs/ref/*.txt
```

Tables and figures can come out garbled; check the PDF before relying on a bit
position. In code comments, cite the document number and the page or section,
not the text file's line number.
