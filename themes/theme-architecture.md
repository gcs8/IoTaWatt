# Theme architecture: browser policy

## 4.2.5 Content Security Policy

The firmware sends this policy for theme HTML under `/themes/`, including
when it selects a gzip representation:

```text
default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self'; connect-src 'self'; frame-ancestors 'none'; base-uri 'self'; form-action 'self'
```

`connect-src 'self'` limits theme API requests to the device origin. An
`http:` scheme source would also allow HTTPS destinations under CSP3.
F6/F7 cross-origin peer fetches need their own policy before they can
ship. A peer's CORS response alone cannot relax the page's CSP.

This policy does not isolate a theme from the same-origin device API.
Install only themes you trust with the viewer's permissions.
