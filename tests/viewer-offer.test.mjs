import test from 'node:test';
import assert from 'node:assert/strict';

const { waitForViewerCandidates } = await import('../web/codec.js');

const tailmuxHost = { needsViewerCandidates: true };

function fakePeer(state) {
  const pc = new EventTarget();
  pc.iceGatheringState = state;
  pc.listeners = 0;
  const add = pc.addEventListener.bind(pc);
  const remove = pc.removeEventListener.bind(pc);
  pc.addEventListener = (type, fn) => { pc.listeners++; add(type, fn); };
  pc.removeEventListener = (type, fn) => { pc.listeners--; remove(type, fn); };
  return pc;
}

function setState(pc, state) {
  pc.iceGatheringState = state;
  pc.dispatchEvent(new Event('icegatheringstatechange'));
}

test('waitForViewerCandidates does not wait for other hosts', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  for (const host of [{}, null, undefined, 42, true, { needsViewerCandidates: false }, { needsViewerCandidates: 'yes' }]) {
    const pc = fakePeer('gathering');
    await waitForViewerCandidates(pc, host, 2000);
    assert.equal(pc.listeners, 0);
  }
});

test('waitForViewerCandidates resolves at once when gathering is complete', async () => {
  const pc = fakePeer('complete');
  await waitForViewerCandidates(pc, tailmuxHost, 2000);
  assert.equal(pc.listeners, 0);
});

test('waitForViewerCandidates waits through other states until complete', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const pc = fakePeer('new');
  let done = false;
  const wait = waitForViewerCandidates(pc, tailmuxHost, 2000).then(() => { done = true; });
  setState(pc, 'gathering');
  t.mock.timers.tick(1999);
  await Promise.resolve();
  assert.equal(done, false);
  assert.equal(pc.listeners, 1);
  setState(pc, 'complete');
  await wait;
  assert.equal(pc.listeners, 0);
});

test('waitForViewerCandidates gives up after the timeout', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const pc = fakePeer('gathering');
  let done = false;
  const wait = waitForViewerCandidates(pc, tailmuxHost, 2000).then(() => { done = true; });
  t.mock.timers.tick(1999);
  await Promise.resolve();
  assert.equal(done, false);
  t.mock.timers.tick(1);
  await wait;
  assert.equal(pc.listeners, 0);
});
