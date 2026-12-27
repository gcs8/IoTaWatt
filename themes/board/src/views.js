// One line per page that has its own file. The browser loads it on first use.
// Each module exports mount(el, ctx) and returns a cleanup function. See README.
export const views = {
  graphs: () => import('./graphs.js'),
  setup: () => import('./setup.js'),
  tools: () => import('./tools.js'),
};
