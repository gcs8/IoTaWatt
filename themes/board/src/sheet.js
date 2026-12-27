// The style sheet that Setup and Tools share. Loaded once, before either draws.
let sheet;
export const styled = () => sheet ||= new Promise(done => {
  const link = Object.assign(document.createElement('link'), {rel: 'stylesheet', href: 'setup.css', onload: done, onerror: done});
  document.head.append(link);
});
