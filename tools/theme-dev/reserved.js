// scan_private.py takes an assignment to `sn` for a serial number. The minifier
// does not reuse a name that the code reads as a global, so this line keeps it
// from calling a variable that. The condition is never true and nothing sets these names.
if (self['']) [sn, Sn, sN, SN];
