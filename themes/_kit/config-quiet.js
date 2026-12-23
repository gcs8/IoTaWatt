// The client module starts a watchdog that reports a theme as broken unless it
// calls sf.ready() within ten seconds. The page is already running when it
// loads Setup, so config.js answers for it. Hold back the page's own callback,
// or it would believe that this view has finished loading.
const sf = window.sf ||= {};
export const ready = sf.ready;
sf.ready = undefined;
