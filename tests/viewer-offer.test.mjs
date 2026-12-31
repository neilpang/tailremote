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

test('connect posts fresh SDP only for a live session', async t => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const base = 'v=0\r\n';
  const line = 'a=candidate:1 1 udp 1 a.local 59894 typ host\r\n';
  const sent = [];

  function Peer() {
    return Object.assign(fakePeer('gathering'), {
      createDataChannel: () => new EventTarget(),
      addTransceiver: () => ({}),
      createOffer: async () => ({ type: 'offer', sdp: base }),
      async setLocalDescription(d) { this.localDescription = d; },
      async setRemoteDescription() {},
      close() {}
    });
  }

  const el = {
    addEventListener() {},
    classList: { remove() {} },
    style: {}
  };
  const mocks = {
    RTCPeerConnection: Peer,
    RTCRtpReceiver: {},
    MediaStream: class {},
    BroadcastChannel: undefined,
    window: { RTCPeerConnection: Peer, addEventListener() {} },
    document: {
      documentElement: { lang: 'en' },
      addEventListener() {},
      getElementById: id => id === 'touchCursor' ? null : el
    },
    fetch: async (path, opt) => {
      sent.push([path, opt.method, JSON.parse(opt.body).sdp]);
      return Response.json({ sessionID: 's1', sdp: base });
    }
  };

  for (const [key, value] of Object.entries(mocks)) {
    const old = Object.getOwnPropertyDescriptor(globalThis, key);
    t.after(() => old
      ? Object.defineProperty(globalThis, key, old)
      : Reflect.deleteProperty(globalThis, key));
    Object.defineProperty(globalThis, key, {
      value, configurable: true
    });
  }

  const { initSession } = await import('../web/session.js');
  for (const mode of ['complete', 'timeout', 'stop', 'plain']) {
    sent.length = 0;
    const s = initSession({
      getHost: () => mode === 'plain' ? {} : tailmuxHost,
      getDisplay: () => ({
        id: 'd', pixelWidth: 1280, pixelHeight: 720
      }),
      getPrefs: () => ({ codec: 'H264', fps: 60, audio: false }),
      getOfferFps: () => 60,
      onDisplayChange() {},
      getInput: () => ({ releaseAll() {} })
    });
    const ready = s.connect();
    await new Promise(setImmediate);
    const pc = s.current.pc;

    if (mode !== 'plain') {
      t.mock.timers.tick(1999);
      await new Promise(setImmediate);
      assert.deepEqual(sent, []);
      pc.localDescription = { type: 'offer', sdp: base + line };
      if (mode === 'stop') s.stopSession();
      if (mode === 'complete') setState(pc, 'complete');
      else t.mock.timers.tick(1);
    }

    await ready;
    assert.deepEqual(sent, mode === 'stop' ? [] :
      [['/api/offer', 'POST', mode === 'plain' ? base : base + line]]);
    assert.equal(pc.listeners, 0);
    s.stopSession({ deleteRemote: false });
  }
});
