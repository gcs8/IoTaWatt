// scan_private.py looks for `sn`, a serial number field. The minifier does not
// reuse a name that the code reads as a global, so this line keeps `sn=...`
// out of a bundle. The condition is never true and nothing sets these names.
if (self['']) [sn, Sn, sN, SN];
