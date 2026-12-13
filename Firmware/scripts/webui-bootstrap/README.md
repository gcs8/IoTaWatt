# Bootstrap for the web UI

The embedded web UI pages (`SD/index.htm` and `SD/edit.htm`) share a trimmed build of [Bootstrap](https://getbootstrap.com) 5.3 with the IoTaWatt theme. Gzipped in firmware flash, the two files take 29,297 bytes (about 29 KB):

| File | Contents | Size (gzip) |
|---|---|---:|
| `SD/bootstrap.min.css` | Reboot, grid, forms, buttons, tables, navbar, dropdown, offcanvas, cards, alerts, list group, utility subset, light and dark themes, and used [Bootstrap Icons](https://icons.getbootstrap.com) | 20,595 B |
| `SD/bootstrap.min.js` | Collapse, Dropdown, Offcanvas (no Popper, since every dropdown is in the menu bar) | 8,702 B |

Both outputs are committed so the firmware build does not require Node.js. Rebuild them only through this directory:

```sh
cd Firmware/scripts/webui-bootstrap
npm ci            # exact versions from package-lock.json
npm run build     # writes ../../../SD/bootstrap.min.css and .js
```

- **Theme, components, and utilities.** `src/iotawatt-bootstrap.scss`.
- **JavaScript components.** `src/iotawatt-bootstrap.js`. Any dropdown outside the menu bar needs real Popper (remove `--alias` in `build.sh`).
- **Icons.** Listed in `icons.js` and referenced as `<i class="ico ico-NAME"></i>`.

Page-specific styles live in `SD/cnfstyle.css`; the shared menu bar is `SD/iotanav.js`.

Bootstrap and Bootstrap Icons are MIT-licensed, and their notices remain in the built files.
