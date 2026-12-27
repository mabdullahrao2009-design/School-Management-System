# Vendored PDF libraries

These files are committed locally so PDF downloads work with **no
runtime CDN** and no internet connection on the school PC. Pages load
them with plain relative `<script src="../assets/vendor/...">` tags
only where a PDF is generated (Student Home voucher, Result Card,
Timetable, Fees). Never replace them with a CDN link.

| File | Library | Pinned version | License | Size (bytes) | SHA-256 |
|---|---|---|---|---|---|
| `jspdf.umd.min.js` | [jsPDF](https://github.com/parallax/jsPDF) | 2.5.2 | MIT | 365730 | `85ba2cc3ff858a20fa49fe6e457bec863ea40b55a9f3725e58a940e62f6f61a4` |
| `jspdf.plugin.autotable.min.js` | [jsPDF-AutoTable](https://github.com/simonbengtsson/jsPDF-AutoTable) | 3.8.2 | MIT | 38976 | `27a9c3b61843c6312b87f142d40fe77c0f0f054c9f3cdeccc4bfd5f3322859c8` |

## Source URLs (downloaded 2026-12-25)

GitHub release-asset URLs for these tags returned 404 and the GitHub
API was rate-limited, so the official builds were taken from the
cdnjs mirror of the official npm packages (recorded exactly):

- jsPDF 2.5.2:
  `https://cdnjs.cloudflare.com/ajax/libs/jspdf/2.5.2/jspdf.umd.min.js`
  (file header confirms "Version 2.5.2", MIT License)
- jsPDF-AutoTable 3.8.2:
  `https://cdnjs.cloudflare.com/ajax/libs/jspdf-autotable/3.8.2/jspdf.plugin.autotable.min.js`
  (file header confirms "jsPDF AutoTable plugin v3.8.2", MIT License)

Both were verified as real JavaScript with `node --check` and by
generating sample PDFs in Node (result card, timetable, fee voucher)
through `frontend/js/pdf.js`.

## Updating

1. Pick a jsPDF + AutoTable pair whose versions are compatible
   (AutoTable 3.8.x pairs with jsPDF 2.5.x; AutoTable 5.x needs
   jsPDF 3.x — do not mix majors blindly).
2. Download the UMD builds from the official GitHub releases
   (parallax/jsPDF, simonbengtsson/jsPDF-AutoTable) or the cdnjs /
   unpkg mirror of the official package. Keep the same file names.
3. Run `node --check` on both files, regenerate the sample PDFs,
   then update the version, size, source URL and SHA-256 in the
   table above (`sha256sum *.js`).

## Known limitation: Urdu / non-Latin names

jsPDF's built-in Helvetica font has no Urdu glyphs. `frontend/js/pdf.js`
therefore replaces characters outside the Latin-1 range with `?` in
PDF text so generation never crashes or produces corrupt output; the
web pages themselves always show the real name. Embedding a Unicode
font (for example Noto Nastaliq Urdu) as a base64 font file is the
future fix if Urdu names must print exactly.
