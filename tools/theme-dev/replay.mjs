import {setTimeout as delay} from 'node:timers/promises';

// route.fetch() for a test that needs the answer. The preview refuses overlapping
// requests with an empty 429, where the meter queues them.
export async function replay(route) {
  for (let i = 0; i < 100; i++) {
    const reply = await route.fetch();
    if (reply.status() !== 429) return reply;
    await delay(50);
  }
  throw new Error('still busy: ' + route.request().url());
}
