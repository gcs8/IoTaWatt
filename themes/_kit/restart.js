// Restart the meter and wait until it answers again. Recovery does the same.
import './config.js'; // first: it deals with the client's watchdog
import {send, sleep} from '../../recovery/steadfast-api.v1.js';
import {exclusive} from './api.js';

// Never throws. Resolves to 'back', 'refused' (with the reason), 'same' if the
// meter answers but did not restart, or 'silent' after three minutes. Nothing
// else is sent meanwhile. Without a login a 401 also shows that it is up.
// With follow false it is 'sent' as soon as the meter took the command, for a
// page whose own address ends with the restart.
export const restart = (follow = true) => exclusive(async () => {
  const since = Date.now();
  let lost = false; // the command, perhaps: then a 401 proves nothing until the meter was away
  try { await send('/command?restart'); }
  catch (error) {
    // Without an answer the command may still have arrived. Wait and see.
    if (error.kind !== 'offline') return {state: 'refused', kind: error.kind, reason: error.message};
    lost = true;
  }
  if (!follow) return {state: 'sent'};
  for (let tries = 0, same = 0; tries < 36; tries++) {
    await sleep(5000);
    let up = 0;
    try { up = JSON.parse((await send('/status?stats', {credentials: 'omit', timeout: 4000})).text).stats.runseconds; }
    catch (error) {
      if (error.kind !== 'auth') { lost = false; continue; }
      if (lost) up = Infinity;
    }
    if (1000 * up <= Date.now() - since) return {state: 'back'};
    if (++same > 2) return {state: 'same'};
  }
  return {state: 'silent'};
});
