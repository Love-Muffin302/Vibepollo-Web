import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { localRoute, test, expect, type Page } from './fixtures';

const screenshotDirectory = process.env.VIBEPOLLO_TEST_OUTPUT || process.env.VIBESHINE_TEST_OUTPUT || join(tmpdir(), 'vibepollo-ui-results');

type SessionPayload = Record<string, unknown>;

const testGameId = 1_234_567_890;

interface BrowserStreamFixtureOptions {
  delayTerminateMs?: number;
  failConnection?: boolean;
  /** Nothing arrives on the event stream, and the browser needs an address of the host. */
  heldBackEvents?: boolean;
  includeApp?: boolean;
  rejectFullscreen?: boolean;
  /** The app that runs on the host, or 0 while someone only streams the desktop. */
  runningAppId?: number;
  runningSession?: boolean;
  unreachableHost?: boolean;
}

async function installBrowserStreamFixtures(
  page: Page,
  options: BrowserStreamFixtureOptions = {},
): Promise<SessionPayload[]> {
  const sessions: SessionPayload[] = [];
  let sessionRunning = options.runningSession === true;

  await page.addInitScript(
    ({ rejectFullscreen }) => {
      const fullscreenCalls: string[] = [];
      Object.defineProperty(Element.prototype, 'requestFullscreen', {
        configurable: true,
        value: function requestFullscreen() {
          fullscreenCalls.push((this as HTMLElement).id || this.tagName.toLocaleLowerCase());
          return rejectFullscreen
            ? Promise.reject(new Error('Fullscreen request rejected'))
            : Promise.resolve();
        },
      });
      if (rejectFullscreen) {
        // Chromium exposes prefixed request methods alongside the standard
        // method. Remove every native path so this fixture reaches the
        // component's pseudo-fullscreen fallback deterministically.
        for (const prototype of [Element.prototype, HTMLVideoElement.prototype]) {
          for (const method of ['webkitRequestFullscreen', 'webkitRequestFullScreen']) {
            Object.defineProperty(prototype, method, { configurable: true, value: undefined });
          }
        }
        for (const method of ['webkitEnterFullscreen', 'webkitEnterFullScreen']) {
          Object.defineProperty(HTMLVideoElement.prototype, method, {
            configurable: true,
            value: undefined,
          });
        }
      }
      Object.assign(window, { __browserStreamFullscreenCalls: fullscreenCalls });
    },
    { rejectFullscreen: options.rejectFullscreen === true },
  );
  const network = {
    heldBackEvents: options.heldBackEvents === true,
    unreachableHost: options.unreachableHost === true,
  };
  await page.addInitScript(({ heldBackEvents, unreachableHost }) => {
    const inputMessages: unknown[] = [];
    const reliableInputMessages: unknown[] = [];
    const hapticEffects: unknown[] = [];
    const gamepad = {
      axes: [0.5, 0, 0, 0],
      buttons: Array.from({ length: 18 }, (_value, index) => ({
        pressed: index === 0,
        touched: index === 0,
        value: index === 0 ? 1 : 0,
      })),
      connected: true,
      hapticActuators: [
        {
          playEffect: (_kind: string, effect: unknown) => {
            hapticEffects.push(effect);
            return Promise.resolve('complete');
          },
        },
      ],
      // Match Chromium's canonical Xbox mapping. The legacy fallback treats a
      // bare "Wireless Controller" as PlayStation, so keep the vendor token
      // explicit in this Xbox fixture.
      id: 'Xbox 360 Controller (XInput STANDARD GAMEPAD)',
      index: 0,
      mapping: 'standard',
      timestamp: 1,
    };
    Object.defineProperties(window.navigator, {
      getGamepads: { configurable: true, value: () => [gamepad] },
    });
    Object.assign(window, {
      __browserStreamGamepad: gamepad,
      __browserStreamHaptics: hapticEffects,
      __browserStreamInputs: inputMessages,
      __browserStreamReliableInputs: reliableInputMessages,
    });

    class FakeDataChannel {
      label: string;
      readyState = 'connecting';
      onopen: (() => void) | null = null;
      onclose: (() => void) | null = null;
      onerror: (() => void) | null = null;
      onmessage: ((event: { data: string }) => void) | null = null;
      constructor(label: string) {
        this.label = label;
      }
      send(payload: string): void {
        try {
          const message: unknown = JSON.parse(payload);
          inputMessages.push(message);
          if (this.label === 'input-reliable') reliableInputMessages.push(message);
        } catch {
          // The fixture only needs to observe JSON input messages.
        }
      }
      close(): void {
        this.readyState = 'closed';
        this.onclose?.();
      }
    }

    class FakePeerConnection {
      connectionState = 'new';
      onconnectionstatechange: (() => void) | null = null;
      onicecandidate: ((event: { candidate: null }) => void) | null = null;
      ontrack: ((event: unknown) => void) | null = null;
      remoteDescription: unknown = null;
      private readonly channels: FakeDataChannel[] = [];
      private statsCount = 0;

      constructor() {
        Object.assign(window, { __browserStreamPeer: this });
      }

      addTransceiver(): { setCodecPreferences: () => void } {
        return { setCodecPreferences: () => undefined };
      }

      createDataChannel(label: string): FakeDataChannel {
        const channel = new FakeDataChannel(label);
        this.channels.push(channel);
        if (label === 'input') Object.assign(window, { __browserStreamInputChannel: channel });
        window.setTimeout(() => {
          channel.readyState = 'open';
          channel.onopen?.();
        }, 0);
        return channel;
      }

      async createOffer(): Promise<RTCSessionDescriptionInit> {
        return {
          type: 'offer',
          sdp: 'v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=rtpmap:96 H264/90000\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\n',
        };
      }

      async setLocalDescription(): Promise<void> {}

      async setRemoteDescription(description: unknown): Promise<void> {
        this.remoteDescription = description;
        if (!heldBackEvents) this.finishConnecting();
      }

      private finishConnecting(): void {
        window.setTimeout(() => {
          this.connectionState = unreachableHost ? 'failed' : 'connected';
          this.onconnectionstatechange?.();
        }, 0);
      }

      getReceivers(): [] {
        return [];
      }

      async addIceCandidate(): Promise<void> {
        if (this.connectionState === 'new') this.finishConnecting();
      }

      async getStats(): Promise<Map<string, Record<string, unknown>>> {
        this.statsCount += 1;
        return new Map([
          [
            'video-inbound',
            {
              id: 'video-inbound',
              type: 'inbound-rtp',
              kind: 'video',
              bytesReceived: this.statsCount * 100_000,
              framesDecoded: this.statsCount * 6,
              framesReceived: this.statsCount * 6,
              framesDropped: 2,
              packetsReceived: this.statsCount * 8,
              jitter: 0.004,
              codecId: 'video-codec',
            },
          ],
          ['video-codec', { id: 'video-codec', type: 'codec', mimeType: 'video/H264' }],
          [
            'candidate-pair',
            {
              id: 'candidate-pair',
              type: 'candidate-pair',
              state: 'succeeded',
              selected: true,
              currentRoundTripTime: 0.024,
              protocol: 'udp',
            },
          ],
        ]);
      }

      close(): void {
        this.connectionState = 'closed';
        for (const channel of this.channels) channel.close();
      }
    }

    class FakeEventSource extends EventTarget {
      onerror: (() => void) | null = null;
      constructor() {
        super();
        Object.assign(window, { __browserStreamEvents: this });
      }
      close(): void {}
    }

    Object.assign(window, {
      RTCPeerConnection: FakePeerConnection,
      EventSource: FakeEventSource,
    });
  }, network);

  await localRoute(page, '**/api/**', async (route) => {
    const request = route.request();
    const path = new URL(request.url()).pathname;
    if (!path.startsWith('/api/')) {
      await route.fallback();
      return;
    }
    let body: unknown = { status: true };
    if (path === '/api/auth/status') {
      body = { authenticated: true, login_required: false, credentials_configured: true };
    } else if (path === '/api/configLocale') {
      body = { locale: 'en' };
    } else if (path === '/api/csrf-token') {
      body = { csrf_token: 'browser-stream-test' };
    } else if (path === '/api/apps') {
      body = options.includeApp
        ? {
            apps: [
              {
                id: String(testGameId),
                index: 0,
                name: 'Test Game',
                uuid: 'browser-stream-test-app',
              },
              {
                id: '2147483506',
                index: 1,
                name: 'Remote Input',
                'remote-session': 'input',
                uuid: 'browser-stream-test-input',
              },
            ],
          }
        : { apps: [] };
    } else if (path === '/api/session/status') {
      const appRunning = sessionRunning && options.runningAppId !== 0;
      body = {
        status: true,
        activeSessions: sessionRunning ? 1 : 0,
        appRunning,
        appId: appRunning ? options.runningAppId : 0,
      };
    } else if (path === '/api/apps/close' && request.method() === 'POST') {
      if (options.delayTerminateMs) {
        await new Promise((resolve) => setTimeout(resolve, options.delayTerminateMs));
      }
      sessionRunning = false;
      body = { status: true };
    } else if (path === '/api/webrtc/capabilities') {
      body = {
        enabled: true,
        availability: { state: 'ready' },
        codecs: {
          h264: { supported: true, hdr: false },
          hevc: { supported: false, hdr: false },
          av1: { supported: false, hdr: false },
        },
        hdr_policy: 'automatic',
        hdr_policy_allows: false,
        limits: {
          min_dimension: 64,
          max_dimension: 4096,
          min_fps: 1,
          max_fps: 240,
          min_bitrate_kbps: 0,
          max_bitrate_kbps: 500_000,
        },
      };
    } else if (path === '/api/webrtc/sessions' && request.method() === 'POST') {
      sessions.push(request.postDataJSON() as SessionPayload);
      body = options.failConnection
        ? { status: false, error: 'Browser stream fixture rejected the session.' }
        : { status: true, session: { id: 'browser-stream-test' }, ice_servers: [] };
    } else if (path.endsWith('/offer') && request.method() === 'POST') {
      body = {
        status: true,
        answer_ready: true,
        type: 'answer',
        sdp: 'v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=rtpmap:96 H264/90000\r\n',
      };
    } else if (path.endsWith('/ice') && request.method() === 'GET') {
      const candidate = 'candidate:1 1 udp 1 192.0.2.1 47998 typ host';
      body = options.heldBackEvents
        ? { candidates: [{ candidate, sdpMid: '0', sdpMLineIndex: 0, index: 1 }], next_since: 1 }
        : { candidates: [], next_since: 0 };
    } else if (path.startsWith('/api/webrtc/sessions/')) {
      body = { status: true };
    }
    await route.fulfill({ json: body });
  });

  return sessions;
}

for (const width of [1440, 390]) {
  test(`browser stream pacing and performance overlay remain usable at ${width}px`, async ({
    page,
  }) => {
    const sessions = await installBrowserStreamFixtures(page);
    await page.setViewportSize({ width, height: width === 390 ? 844 : 1000 });
    await page.goto('/v2/stream');

    await expect(page.getByRole('heading', { name: 'Stream settings' })).toBeVisible();
    await expect(page.locator('#browser-stream-pacing-slack')).toHaveValue('2');
    await expect(page.locator('#browser-stream-max-frame-age')).toHaveValue('1');
    await page.getByRole('button', { name: 'Smooth' }).click();
    await page.locator('#browser-stream-pacing-slack').fill('4');
    await page.locator('#browser-stream-max-frame-age').fill('3');
    await expect(page.locator('#browser-stream-max-frame-age')).toHaveValue('3');
    await expect
      .poll(() =>
        page.evaluate(() => {
          const saved = JSON.parse(localStorage.getItem('sunshine.webrtc.session_config') ?? '{}');
          return {
            mode: saved.videoPacingMode,
            slack: saved.videoPacingSlackMs,
            frames: saved.videoMaxFrameAgeFrames,
          };
        }),
      )
      .toEqual({ mode: 'smoothness', slack: 4, frames: 3 });
    await page.reload();
    await expect(page.locator('#browser-stream-pacing-slack')).toHaveValue('4');
    await expect(page.locator('#browser-stream-max-frame-age')).toHaveValue('3');
    const autoFullscreen = page.getByRole('checkbox', { name: 'Auto Fullscreen' });
    await expect(autoFullscreen).toBeChecked();
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-expanded.png`),
      fullPage: true,
    });
    const streamToggle = page.locator('[aria-controls="browser-stream-surface"]');
    await streamToggle.click();
    await expect(streamToggle).toHaveAttribute('aria-expanded', 'false');
    await expect(page.locator('#browser-stream-surface')).toBeHidden();
    await expect(page.locator('#browser-stream-surface video')).toHaveCount(1);
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-collapsed.png`),
      fullPage: true,
    });
    await streamToggle.click();
    await expect(streamToggle).toHaveAttribute('aria-expanded', 'true');
    await expect(page.locator('#browser-stream-surface')).toBeVisible();
    await autoFullscreen.uncheck();
    await expect
      .poll(() =>
        page.evaluate(
          () =>
            JSON.parse(localStorage.getItem('sunshine.webrtc.session_config') ?? '{}')
              .autoFullscreen,
        ),
      )
      .toBe(false);
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-preferences.png`),
      fullPage: true,
    });
    await autoFullscreen.check();
    await page.locator('#browser-stream-fps').fill('20');
    await expect(page.locator('#browser-stream-max-frame-age')).toHaveValue('2');
    await page.locator('#browser-stream-fps').fill('60');
    await page.locator('#browser-stream-max-frame-age').fill('3');
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-pacing.png`),
      fullPage: true,
    });

    await page.getByRole('button', { name: 'Start browser stream' }).click();
    await expect(page.getByText('Connected', { exact: true })).toBeVisible();
    await expect.poll(() => sessions.length).toBe(1);
    await streamToggle.scrollIntoViewIfNeeded();
    await streamToggle.click();
    await expect(streamToggle).toHaveAttribute('aria-expanded', 'false');
    await expect(
      page.getByText('Input forwarding pauses while the stream is minimized'),
    ).toBeVisible();
    await expect(page.getByRole('button', { name: 'Disconnect stream' })).toBeVisible();
    await streamToggle.focus();
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-active-collapsed.png`),
      fullPage: false,
    });
    await streamToggle.click();
    await expect(streamToggle).toHaveAttribute('aria-expanded', 'true');
    await expect
      .poll(() =>
        page.evaluate(
          () =>
            (window as typeof window & { __browserStreamFullscreenCalls?: string[] })
              .__browserStreamFullscreenCalls?.length ?? 0,
        ),
      )
      .toBeGreaterThan(0);
    expect(sessions[0]).toMatchObject({
      video_pacing_mode: 'smoothness',
      video_pacing_slack_ms: 4,
      video_max_frame_age_ms: 50,
    });

    await page.getByRole('checkbox', { name: 'Show performance overlay' }).check();
    await expect(page.locator('.stream-performance-overlay')).toContainText('FPS:');
    await expect(page.locator('.stream-performance-overlay')).toContainText('Bitrate:');
    await expect(page.locator('.stream-performance-overlay')).toContainText('Latency:');
    await expect(page.locator('.stream-performance-overlay')).toContainText('Dropped:');
    await expect(page.locator('.stream-performance-overlay')).toContainText('Latency: 24 ms RTT');
    await expect(page.locator('.stream-performance-overlay')).toContainText('Dropped: 2');
    await expect(page.locator('.stream-performance-overlay')).toContainText(/FPS:\s+\d+/);
    await expect(page.locator('.stream-performance-overlay')).toContainText(/Bitrate:\s+\S+/);
    await expect(page.locator('.stream-performance-overlay')).toContainText('video/H264');
    await expect(page.locator('.stream-performance-overlay')).toHaveCSS('pointer-events', 'none');
    const pointerInputCount = await page.evaluate(
      () =>
        (
          (window as typeof window & { __browserStreamInputs?: unknown[] }).__browserStreamInputs ??
          []
        ).filter(
          (message) =>
            Boolean(message) &&
            typeof message === 'object' &&
            ['mouse_down', 'mouse_up'].includes((message as { type?: string }).type ?? ''),
        ).length,
    );
    await page.locator('.stream-surface').click({ position: { x: 40, y: 40 } });
    await expect
      .poll(() =>
        page.evaluate((before) => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return (
            (messages?.filter(
              (message) =>
                Boolean(message) &&
                typeof message === 'object' &&
                ['mouse_down', 'mouse_up'].includes((message as { type?: string }).type ?? ''),
            ).length ?? 0) - before
          );
        }, pointerInputCount),
      )
      .toBe(2);
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages
            ?.slice()
            .reverse()
            .find(
              (message) =>
                Boolean(message) &&
                typeof message === 'object' &&
                (message as { type?: string }).type === 'gamepad_state',
            );
        }),
      )
      .toMatchObject({
        type: 'gamepad_state',
        gamepadType: 1,
        buttons: 0x1000,
        lsX: 14959,
        lsY: 0,
      });
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          const connect = messages?.find(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string }).type === 'gamepad_connect',
          ) as { capabilities?: number; supportedButtons?: number } | undefined;
          return connect;
        }),
      )
      .toMatchObject({ capabilities: 1 });
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          const connect = messages?.find(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string }).type === 'gamepad_connect',
          ) as { supportedButtons?: number } | undefined;
          return connect?.supportedButtons;
        }),
      )
      .toBeGreaterThan(0x1000);

    await page.getByRole('checkbox', { name: 'Forward browser input' }).uncheck();
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.some(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; buttons?: number }).type === 'gamepad_state' &&
              (message as { buttons?: number }).buttons === 0,
          );
        }),
      )
      .toBe(true);
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.some(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; id?: number }).type === 'gamepad_disconnect' &&
              (message as { id?: number }).id === 0,
          );
        }),
      )
      .toBe(true);
    await page.getByRole('checkbox', { name: 'Forward browser input' }).check();
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.filter(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; id?: number }).type === 'gamepad_connect' &&
              (message as { id?: number }).id === 0,
          ).length;
        }),
      )
      .toBeGreaterThan(1);

    await page.evaluate(() => {
      const gamepad = (
        window as typeof window & { __browserStreamGamepad?: { connected: boolean } }
      ).__browserStreamGamepad;
      if (gamepad) gamepad.connected = false;
    });
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.filter(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; id?: number }).type === 'gamepad_disconnect' &&
              (message as { id?: number }).id === 0,
          ).length;
        }),
      )
      .toBeGreaterThan(1);
    await page.evaluate(() => {
      const gamepad = (
        window as typeof window & { __browserStreamGamepad?: { connected: boolean } }
      ).__browserStreamGamepad;
      if (gamepad) gamepad.connected = true;
    });
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.filter(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; id?: number }).type === 'gamepad_connect' &&
              (message as { id?: number }).id === 0,
          ).length;
        }),
      )
      .toBeGreaterThan(2);

    await page.evaluate(() => {
      const channel = (
        window as typeof window & {
          __browserStreamInputChannel?: { onmessage?: (event: { data: string }) => void };
        }
      ).__browserStreamInputChannel;
      channel?.onmessage?.({
        data: JSON.stringify({
          type: 'gamepad_feedback',
          event: 'rumble',
          id: 0,
          lowfreq: 32767,
          highfreq: 16384,
        }),
      });
      window.dispatchEvent(new Event('blur'));
    });
    await expect
      .poll(() =>
        page.evaluate(() => {
          const messages = (window as typeof window & { __browserStreamInputs?: unknown[] })
            .__browserStreamInputs;
          return messages?.some(
            (message) =>
              Boolean(message) &&
              typeof message === 'object' &&
              (message as { type?: string; buttons?: number; lsX?: number }).type ===
                'gamepad_state' &&
              (message as { buttons?: number }).buttons === 0 &&
              (message as { lsX?: number }).lsX === 0,
          );
        }),
      )
      .toBe(true);
    await expect
      .poll(() =>
        page.evaluate(
          () =>
            (window as typeof window & { __browserStreamHaptics?: unknown[] })
              .__browserStreamHaptics?.length ?? 0,
        ),
      )
      .toBeGreaterThan(0);
    await page.screenshot({
      path: join(screenshotDirectory, `browser-stream-${width}-overlay.png`),
      fullPage: true,
    });
  });
}

test('browser stream auto fullscreen respects opt-out and retains collapsed state on reconnect', async ({
  page,
}) => {
  await installBrowserStreamFixtures(page);
  await page.setViewportSize({ width: 1440, height: 1000 });
  await page.goto('/v2/stream');

  const autoFullscreen = page.getByRole('checkbox', { name: 'Auto Fullscreen' });
  await autoFullscreen.uncheck();
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await expect
    .poll(() =>
      page.evaluate(
        () =>
          (window as typeof window & { __browserStreamFullscreenCalls?: string[] })
            .__browserStreamFullscreenCalls?.length ?? 0,
      ),
    )
    .toBe(0);

  const streamToggle = page.locator('[aria-controls="browser-stream-surface"]');
  await streamToggle.click();
  await expect(page.locator('#browser-stream-surface')).toBeHidden();
  await expect(page.locator('#browser-stream-surface video')).toHaveCount(1);
  await expect(page.getByRole('button', { name: 'Disconnect stream' })).toBeVisible();
  await expect(page.getByRole('checkbox', { name: 'Forward browser input' })).toBeChecked();

  await page.getByRole('button', { name: 'Disconnect stream' }).click();
  await expect(page.getByRole('button', { name: 'Start browser stream' })).toBeVisible();
  await expect(page.locator('#browser-stream-surface')).toBeHidden();

  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await expect(page.locator('#browser-stream-surface')).toBeHidden();
  await expect(streamToggle).toHaveAttribute('aria-expanded', 'false');
});

test('starts the selected game by the id that the host knows it by', async ({ page }) => {
  const sessions = await installBrowserStreamFixtures(page, { includeApp: true });
  await page.goto('/v2/stream');
  await page.getByRole('option', { name: 'Test Game' }).click();
  await expect(page.getByRole('option', { name: 'Remote Input' })).toHaveCount(0);
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  expect(sessions).toHaveLength(1);
  expect(sessions[0]).toMatchObject({ app_id: testGameId, resume: false });
});

test('a saved game that the host no longer offers starts the desktop', async ({ page }) => {
  const sessions = await installBrowserStreamFixtures(page, { includeApp: true });
  await page.addInitScript(() =>
    window.localStorage.setItem('sunshine.webrtc.session_config', JSON.stringify({ appId: '1' })),
  );
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  expect(sessions[0]?.app_id).toBeUndefined();
});

test('goes back to the selected game while it still runs, without ending it', async ({ page }) => {
  const sessions = await installBrowserStreamFixtures(page, {
    includeApp: true,
    runningAppId: testGameId,
    runningSession: true,
  });
  await page.goto('/v2/stream');
  await page.getByRole('option', { name: 'Test Game' }).click();
  await page.getByRole('button', { name: 'Resume', exact: true }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await expect(page.getByRole('dialog')).toHaveCount(0);
  expect(sessions[0]).toMatchObject({ app_id: testGameId, resume: false });
});

test('joins an open desktop stream instead of trying to resume an app', async ({ page }) => {
  const sessions = await installBrowserStreamFixtures(page, {
    runningAppId: 0,
    runningSession: true,
  });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  expect(sessions[0]).toMatchObject({ resume: false });
});

test('browser stream falls back when the browser rejects native fullscreen', async ({ page }) => {
  await installBrowserStreamFixtures(page, { rejectFullscreen: true });
  await page.setViewportSize({ width: 1440, height: 1000 });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await expect(page.locator('.stream-surface--pseudo-fullscreen')).toBeVisible();

  await page.getByRole('button', { name: 'Exit fullscreen' }).click();
  await expect(page.locator('.stream-surface--pseudo-fullscreen')).toHaveCount(0);
  await page.getByRole('button', { name: 'Disconnect stream' }).click();
  await expect(page.locator('.stream-surface--pseudo-fullscreen')).toHaveCount(0);
});

test('browser stream requests fullscreen from the terminate confirmation gesture', async ({
  page,
}) => {
  await installBrowserStreamFixtures(page, {
    delayTerminateMs: 300,
    includeApp: true,
    runningSession: true,
  });
  await page.setViewportSize({ width: 1440, height: 1000 });
  await page.goto('/v2/stream');

  const streamToggle = page.locator('[aria-controls="browser-stream-surface"]');
  await streamToggle.click();
  await expect(page.getByRole('button', { name: 'Terminate' })).toBeVisible();
  await streamToggle.click();
  await page.getByRole('option', { name: 'Test Game' }).click();
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByRole('dialog')).toBeVisible();
  await expect
    .poll(() =>
      page.evaluate(
        () =>
          (window as typeof window & { __browserStreamFullscreenCalls?: string[] })
            .__browserStreamFullscreenCalls?.length ?? 0,
      ),
    )
    .toBe(0);

  await page.getByRole('button', { name: 'Terminate & Start' }).click();
  // The close request is intentionally delayed. A fullscreen call observed
  // while it is pending proves it began in the trusted confirmation event.
  await expect
    .poll(() =>
      page.evaluate(
        () =>
          (window as typeof window & { __browserStreamFullscreenCalls?: string[] })
            .__browserStreamFullscreenCalls?.length ?? 0,
      ),
    )
    .toBeGreaterThan(0);
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
});

test('a browser without a path to the host is sent to the network settings', async ({ page }) => {
  await installBrowserStreamFixtures(page, { includeApp: true, unreachableHost: true });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  const alert = page.getByRole('alert');
  await expect(alert).toContainText('This browser found no path to the host.');
  await alert.getByRole('link', { name: 'Open network settings' }).click();
  await expect(page).toHaveURL(/\/v2\/settings\?category=network#setting-webrtc_stun_servers$/);
});

test('losing an established stream does not blame the network settings', async ({ page }) => {
  await installBrowserStreamFixtures(page, { includeApp: true });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await page.evaluate(() => {
    const peer = (window as unknown as { __browserStreamPeer: RTCPeerConnection })
      .__browserStreamPeer;
    Object.assign(peer, { connectionState: 'failed' });
    peer.onconnectionstatechange?.(new Event('connectionstatechange'));
  });
  const alert = page.getByRole('alert');
  await expect(alert).toContainText('The browser stream connection failed.');
  await expect(alert.getByRole('link')).toHaveCount(0);
});

test('a web tunnel that holds the event stream back does not stop the stream', async ({ page }) => {
  await page.clock.install();
  await installBrowserStreamFixtures(page, { heldBackEvents: true });
  await page.goto('/v2/stream');
  const poll = page.waitForRequest(/\/ice\?since=0$/);
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await page.waitForRequest(/\/offer$/);
  await page.clock.fastForward(3_000);
  await poll;
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
});

test('the page leaves an event stream with signs of life alone', async ({ page }) => {
  await page.clock.install();
  await installBrowserStreamFixtures(page);
  const polls: string[] = [];
  page.on('request', (request) => {
    if (request.url().includes('/ice?since=')) polls.push(request.url());
  });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await page.evaluate(() => {
    const events = (window as unknown as { __browserStreamEvents: EventTarget })
      .__browserStreamEvents;
    events.dispatchEvent(new Event('keepalive'));
  });
  await page.clock.fastForward(3_000);
  await page.clock.fastForward(3_000);
  await page.waitForTimeout(500);
  expect(polls).toEqual([]);
});

test('browser stream exits auto fullscreen when connection startup fails', async ({ page }) => {
  await installBrowserStreamFixtures(page, { failConnection: true, rejectFullscreen: true });
  await page.setViewportSize({ width: 1440, height: 1000 });
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream' }).click();

  await expect(page.getByText(/WebRTC session identifier/)).toBeVisible();
  await expect(page.locator('.stream-surface--pseudo-fullscreen')).toHaveCount(0);
  await expect
    .poll(() =>
      page.evaluate(
        () =>
          (window as typeof window & { __browserStreamFullscreenCalls?: string[] })
            .__browserStreamFullscreenCalls?.length ?? 0,
      ),
    )
    .toBeGreaterThan(0);
});

async function touchStream(page: Page, type: string, options: Record<string, unknown> = {}) {
  await page.locator('.stream-surface').evaluate(
    (surface, { type, options }) => {
      const bounds = surface.querySelector('video')!.getBoundingClientRect();
      surface.dispatchEvent(
        new PointerEvent(type, {
          bubbles: true,
          cancelable: true,
          pointerType: 'touch',
          pointerId: 1,
          isPrimary: true,
          button: 0,
          buttons: type === 'pointerup' ? 0 : 1,
          clientX: bounds.left + bounds.width / 2,
          clientY: bounds.top + bounds.height / 2,
          width: 24,
          height: 24,
          ...options,
        }),
      );
    },
    { type, options },
  );
}

async function pointerMessages(page: Page) {
  return page.evaluate(() =>
    ((window as any).__browserStreamInputs as Record<string, unknown>[]).filter((input) =>
      ['mouse_move', 'mouse_down', 'mouse_up'].includes(String(input.type)),
    ),
  );
}

async function startTouchStream(page: Page) {
  await installBrowserStreamFixtures(page);
  await page.goto('/v2/stream');
  await page.getByRole('checkbox', { name: 'Auto Fullscreen' }).uncheck();
  await page.getByRole('button', { name: 'Start browser stream', exact: true }).click();
  await expect(page.getByText('Connected', { exact: true })).toBeVisible();
  await expect(page.locator('.stream-stage__input-status')).toHaveAttribute('data-ready', 'true');
}

test.describe('v2 touch browser gestures', () => {
  test.use({ hasTouch: true });

  for (const width of [390, 1440]) {
    test(`trusted tap sends exactly one left click at ${width}px`, async ({ page }) => {
      await page.setViewportSize({ width, height: 1000 });
      await startTouchStream(page);
      const surface = page.locator('.stream-surface');
      await expect(surface).toHaveCSS('touch-action', 'none');
      await surface.scrollIntoViewIfNeeded();
      const bounds = await surface.locator('video').boundingBox();
      await page.touchscreen.tap(bounds!.x + bounds!.width / 2, bounds!.y + bounds!.height / 2);
      expect(await pointerMessages(page)).toMatchObject([
        { type: 'mouse_down', button: 0, x: 0.5, y: 0.5 },
        { type: 'mouse_up', button: 0, x: 0.5, y: 0.5 },
      ]);
      expect(await pointerMessages(page)).toHaveLength(2);
    });
  }

  test('drag ignores every secondary event and clamps its release outside video', async ({
    page,
  }) => {
    await startTouchStream(page);
    await touchStream(page, 'pointerdown');
    const bounds = await page.locator('.stream-surface video').boundingBox();
    await touchStream(page, 'pointermove', { clientX: bounds!.x + bounds!.width * 0.8 });
    const before = await pointerMessages(page);
    expect(before.map((m) => m.type)).toEqual(['mouse_down', 'mouse_move']);
    for (const type of [
      'pointerdown',
      'pointermove',
      'pointerup',
      'pointercancel',
      'lostpointercapture',
    ]) {
      await touchStream(page, type, { pointerId: 2, isPrimary: false, clientX: bounds!.x });
    }
    expect(await pointerMessages(page)).toEqual(before);
    await touchStream(page, 'pointerup', {
      clientX: bounds!.x + bounds!.width + 100,
      clientY: bounds!.y + bounds!.height + 100,
    });
    expect((await pointerMessages(page)).at(-1)).toMatchObject({ type: 'mouse_up', x: 1, y: 1 });
    await touchStream(page, 'pointermove');
    await touchStream(page, 'pointerup');
    expect(await pointerMessages(page)).toHaveLength(3);
  });

  test('touches starting in letterboxing and nonprimary touches cannot become taps', async ({
    page,
  }) => {
    await startTouchStream(page);
    await page.locator('.stream-surface video').evaluate((video) => {
      Object.defineProperties(video, { videoWidth: { value: 100 }, videoHeight: { value: 100 } });
    });
    const bounds = await page.locator('.stream-surface video').boundingBox();
    await touchStream(page, 'pointerdown', { clientX: bounds!.x + 1 });
    await touchStream(page, 'pointermove');
    await touchStream(page, 'pointerup');
    await touchStream(page, 'pointerdown', { pointerId: 2, isPrimary: false });
    await touchStream(page, 'pointermove', { pointerId: 2, isPrimary: false });
    await touchStream(page, 'pointerup', { pointerId: 2, isPrimary: false });
    expect(await pointerMessages(page)).toEqual([]);
  });

  for (const end of ['pointercancel', 'lostpointercapture', 'blur', 'disable input', 'collapse']) {
    test(`${end} discards pending taps and releases drags exactly once`, async ({ page }) => {
      await startTouchStream(page);
      const stop = async () => {
        if (end === 'disable input')
          await page.getByRole('checkbox', { name: 'Forward browser input' }).uncheck();
        else if (end === 'collapse')
          await page.locator('[aria-controls="browser-stream-surface"]').click();
        else if (end === 'blur') await page.locator('.stream-surface').dispatchEvent('blur');
        else await touchStream(page, end);
      };
      const resume = async () => {
        if (end === 'disable input')
          await page.getByRole('checkbox', { name: 'Forward browser input' }).check();
        if (end === 'collapse')
          await page.locator('[aria-controls="browser-stream-surface"]').click();
      };
      await touchStream(page, 'pointerdown');
      await stop();
      await touchStream(page, 'pointerup');
      expect(await pointerMessages(page)).toEqual([]);
      await resume();
      await touchStream(page, 'pointerdown');
      const bounds = await page.locator('.stream-surface video').boundingBox();
      await touchStream(page, 'pointermove', { clientX: bounds!.x + bounds!.width * 0.8 });
      await stop();
      await touchStream(page, 'pointerup');
      expect((await pointerMessages(page)).map((m) => m.type)).toEqual([
        'mouse_down',
        'mouse_move',
        'mouse_up',
      ]);
    });
  }

  test('ordinary mouse still moves immediately and releases its button', async ({ page }) => {
    await startTouchStream(page);
    const surface = page.locator('.stream-surface');
    await surface.scrollIntoViewIfNeeded();
    const bounds = await surface.locator('video').boundingBox();
    await page.mouse.move(bounds!.x + bounds!.width * 0.4, bounds!.y + bounds!.height / 2);
    expect((await pointerMessages(page)).at(-1)).toMatchObject({ type: 'mouse_move' });
    expect((await pointerMessages(page)).at(-1)!.x).toBeCloseTo(0.4, 5);
    await page.mouse.down();
    expect((await pointerMessages(page)).at(-1)).toMatchObject({ type: 'mouse_down', button: 0 });
    const beforeOrphanTouch = await pointerMessages(page);
    // A primary touch that began outside the surface has no captured gesture.
    // Its later move/up/capture-loss must leave the real mouse button held.
    for (const type of ['pointermove', 'pointerup', 'pointercancel', 'lostpointercapture']) {
      await touchStream(page, type);
    }
    expect(await pointerMessages(page)).toEqual(beforeOrphanTouch);
    await page.mouse.move(bounds!.x + bounds!.width * 0.8, bounds!.y + bounds!.height / 2);
    await page.mouse.up();
    expect((await pointerMessages(page)).slice(-3).map((m) => m.type)).toEqual([
      'mouse_down',
      'mouse_move',
      'mouse_up',
    ]);
  });
});

test('v2 touch tap stays frozen and ignores secondary fingers', async ({ page }) => {
  await installBrowserStreamFixtures(page);
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream', exact: true }).click();
  await expect(page.getByRole('button', { name: 'Disconnect stream', exact: true })).toBeVisible();
  await touchStream(page, 'pointerdown');
  const bounds = await page.locator('.stream-surface video').boundingBox();
  await touchStream(page, 'pointermove', { clientX: bounds!.x + bounds!.width / 2 + 4 });
  for (const type of [
    'pointerdown',
    'pointermove',
    'pointerup',
    'pointercancel',
    'lostpointercapture',
  ]) {
    await touchStream(page, type, { pointerId: 2, isPrimary: false });
  }
  expect(await pointerMessages(page)).toEqual([]);
  await touchStream(page, 'pointerup', { clientX: bounds!.x + bounds!.width / 2 + 8 });
  expect(await pointerMessages(page)).toMatchObject([
    { type: 'mouse_down', x: 0.5, y: 0.5 },
    { type: 'mouse_up', x: 0.5, y: 0.5 },
  ]);
  await touchStream(page, 'pointerup');
  expect(await pointerMessages(page)).toHaveLength(2);
});

test('v2 touch drag survives secondary capture loss and releases on cancellation', async ({
  page,
}) => {
  await installBrowserStreamFixtures(page);
  await page.goto('/v2/stream');
  await page.getByRole('button', { name: 'Start browser stream', exact: true }).click();
  await expect(page.getByRole('button', { name: 'Disconnect stream', exact: true })).toBeVisible();
  await expect(page.locator('.stream-surface')).toHaveCSS('touch-action', 'none');
  await touchStream(page, 'pointerdown');
  const bounds = await page.locator('.stream-surface video').boundingBox();
  await touchStream(page, 'pointermove', { clientX: bounds!.x + bounds!.width * 0.8 });
  const before = await pointerMessages(page);
  expect(before.map((m) => m.type)).toEqual(['mouse_down', 'mouse_move']);
  await touchStream(page, 'lostpointercapture', { pointerId: 2, isPrimary: false });
  expect(await pointerMessages(page)).toEqual(before);
  await touchStream(page, 'pointercancel');
  await touchStream(page, 'pointerup');
  expect((await pointerMessages(page)).map((m) => m.type)).toEqual([
    'mouse_down',
    'mouse_move',
    'mouse_up',
  ]);
});

type InputRecord = Record<string, unknown> & { type: string };

async function inputMessages(page: Page, types: string[], reliableOnly = false) {
  const messages: InputRecord[] = await page.evaluate(
    (reliableOnly) =>
      (window as any)[reliableOnly ? '__browserStreamReliableInputs' : '__browserStreamInputs'],
    reliableOnly,
  );
  return messages.filter((message) => types.includes(message.type));
}

async function startStream(page: Page, options: BrowserStreamFixtureOptions = {}) {
  await installBrowserStreamFixtures(page, options);
  await page.goto('/v2/stream');
  await page.getByRole('checkbox', { name: 'Auto Fullscreen' }).uncheck();
  await page.getByRole('button', { name: 'Start browser stream', exact: true }).click();
  await expect(page.locator('.stream-stage__input-status')).toHaveAttribute('data-ready', 'true');
}

test.describe('v2 mouse capture', () => {
  const mouseTypes = ['mouse_move', 'mouse_move_relative', 'mouse_down', 'mouse_up', 'wheel'];
  type MouseState = Pick<PointerEventInit, 'button' | 'buttons' | 'movementX' | 'movementY'>;

  async function fakePointerLock(page: Page, refuse = false) {
    await page.addInitScript((refuse) => {
      let locked: Element | null = null;
      const requests: unknown[] = [];
      const change = (element: Element | null) => {
        locked = element;
        document.dispatchEvent(new Event('pointerlockchange'));
      };
      Object.assign(window, { __pointerLockRequests: requests });
      Object.defineProperty(Document.prototype, 'pointerLockElement', {
        configurable: true,
        get: () => locked,
      });
      Element.prototype.requestPointerLock = async function (options?: PointerLockOptions) {
        requests.push(options ?? null);
        if (refuse) throw new DOMException('Refused', 'SecurityError');
        change(this);
      };
      Document.prototype.exitPointerLock = () => {
        window.setTimeout(() => change(null), 0);
      };
    }, refuse);
  }

  /** Playwright cannot produce the movement of a locked pointer, so dispatch it. */
  async function capturedMouse(page: Page, type: string, state: MouseState) {
    const init = { bubbles: true, cancelable: true, pointerType: 'mouse', ...state };
    await page.locator('.stream-surface').dispatchEvent(type, init);
  }

  const notice = (page: Page) => page.locator('.stream-surface__notice');
  const captureSetting = (page: Page) =>
    page.getByRole('checkbox', { name: 'Capture mouse for games' });

  test('a captured mouse sends raw movement and every button, without positions', async ({
    page,
  }) => {
    await fakePointerLock(page);
    await startStream(page);
    await captureSetting(page).check();
    await expect(notice(page)).toHaveText('Click the stream to capture the mouse');
    const surface = page.locator('.stream-surface');
    await expect(surface).toHaveCSS('cursor', 'pointer');

    // Neither the click that captures the mouse nor moves before it reach the host.
    await surface.hover();
    await page.mouse.down();
    await expect(notice(page)).toContainText('Mouse captured');
    await expect(surface).toHaveCSS('cursor', 'none');
    await capturedMouse(page, 'pointermove', { buttons: 1 });
    await page.mouse.up();
    expect(await inputMessages(page, mouseTypes)).toEqual([]);
    expect(await page.evaluate(() => (window as any).__pointerLockRequests)).toEqual([
      { unadjustedMovement: true },
    ]);

    await capturedMouse(page, 'pointermove', { movementX: 7, movementY: -3 });
    // Aim with the right button held, then fire with the left one.
    await capturedMouse(page, 'pointerdown', { button: 2, buttons: 2 });
    await capturedMouse(page, 'pointermove', { button: 0, buttons: 3, movementX: 2 });
    await capturedMouse(page, 'pointermove', { button: 0, buttons: 2 });
    await capturedMouse(page, 'pointerup', { button: 2, buttons: 0 });
    await surface.dispatchEvent('wheel', { deltaY: 100, bubbles: true, cancelable: true });
    const messages = await inputMessages(page, mouseTypes);
    expect(messages).toMatchObject([
      { type: 'mouse_move_relative', dx: 7, dy: -3 },
      { type: 'mouse_down', button: 2 },
      { type: 'mouse_move_relative', dx: 2, dy: 0 },
      { type: 'mouse_down', button: 0 },
      { type: 'mouse_up', button: 0 },
      { type: 'mouse_up', button: 2 },
      { type: 'wheel', dy: 1 },
    ]);
    for (const message of messages) expect(message).not.toHaveProperty('x');
    // A lost release would leave the button held down on the host.
    expect(await inputMessages(page, mouseTypes, true)).toHaveLength(4);
  });

  test('releasing the mouse releases its buttons and asks for another click', async ({ page }) => {
    await fakePointerLock(page);
    await startStream(page);
    await captureSetting(page).check();
    await page.locator('.stream-surface').click();
    await capturedMouse(page, 'pointerdown', { button: 0, buttons: 1 });
    await page.evaluate(() => document.exitPointerLock());
    await expect(notice(page)).toHaveText('Click the stream to capture the mouse');
    expect((await inputMessages(page, mouseTypes)).map((message) => message.type)).toEqual([
      'mouse_down',
      'mouse_up',
    ]);

    // The setting is remembered, and turning it off brings the normal cursor back.
    await page.reload();
    await expect(captureSetting(page)).toBeChecked();
    await captureSetting(page).uncheck();
    await page.getByRole('button', { name: 'Start browser stream', exact: true }).click();
    await expect(page.locator('.stream-stage__input-status')).toHaveAttribute('data-ready', 'true');
    await page.locator('.stream-surface').click();
    expect((await inputMessages(page, ['mouse_down'])).at(-1)).toHaveProperty('x');
    await expect(notice(page)).toHaveText('');
  });

  test('a refused capture explains what to do and forwards no clicks', async ({ page }) => {
    await fakePointerLock(page, true);
    await startStream(page);
    await captureSetting(page).check();
    await page.locator('.stream-surface').click();
    await expect(notice(page)).toContainText('did not capture the mouse');
    expect(await inputMessages(page, mouseTypes)).toEqual([]);
  });

  test('the shortcut captures and releases without reaching the host', async ({ page }) => {
    await fakePointerLock(page);
    await startStream(page);
    await page.locator('.stream-surface').focus();
    const locked = () => page.evaluate(() => document.pointerLockElement?.id ?? '');
    await page.keyboard.press('Control+Alt+Shift+Z');
    await expect.poll(locked).toBe('browser-stream-surface');
    await page.keyboard.press('Control+Alt+Shift+Z');
    await expect.poll(locked).toBe('');
    const keys = await inputMessages(page, ['key_down', 'key_up']);
    expect(keys.filter((message) => message.code === 'KeyZ')).toEqual([]);

    // The stream ending also gives the mouse back.
    await page.keyboard.press('Control+Alt+Shift+Z');
    await expect.poll(locked).toBe('browser-stream-surface');
    await page.evaluate(() => (window as any).__browserStreamInputChannel.close());
    await expect.poll(locked).toBe('');
  });

  test('Esc reaches the host in fullscreen only while the mouse is captured', async ({ page }) => {
    await fakePointerLock(page);
    await startStream(page, { rejectFullscreen: true });
    await page.getByRole('button', { name: 'Fullscreen', exact: true }).click();
    const surface = page.locator('.stream-surface--pseudo-fullscreen');
    await expect(surface).toBeFocused();
    const escapes = async () =>
      (await inputMessages(page, ['key_down', 'key_up']))
        .filter((message) => message.code === 'Escape')
        .map((message) => message.type);
    await page.keyboard.press('Escape');
    expect(await escapes()).toEqual([]);

    await page.getByRole('checkbox', { name: 'Capture mouse', exact: true }).check();
    await surface.click({ position: { x: 200, y: 200 } });
    await expect(notice(page)).toContainText('Mouse captured');
    // Nothing covers the picture during a game.
    await expect(page.getByRole('button', { name: 'Exit fullscreen' })).toHaveCount(0);
    await page.keyboard.press('Escape');
    expect(await escapes()).toEqual(['key_down', 'key_up']);

    // Holding it still leaves fullscreen, and that gives the mouse back.
    await page.keyboard.down('Escape');
    await expect(surface).toHaveCount(0, { timeout: 5_000 });
    await expect.poll(() => page.evaluate(() => document.pointerLockElement)).toBeNull();
    await page.keyboard.up('Escape');
    expect(await escapes()).toEqual(['key_down', 'key_up', 'key_down', 'key_up']);
  });
});

test('v2 mouse forwards overlapping buttons and keeps browser actions away', async ({ page }) => {
  await startStream(page);
  const surface = page.locator('.stream-surface');
  await surface.scrollIntoViewIfNeeded();
  const bounds = (await surface.locator('video').boundingBox())!;
  await page.mouse.move(bounds.x + bounds.width / 2, bounds.y + bounds.height / 2);
  await page.mouse.down({ button: 'right' });
  await page.mouse.down({ button: 'left' });
  await page.mouse.up({ button: 'left' });
  await page.mouse.up({ button: 'right' });
  expect(await inputMessages(page, ['mouse_down', 'mouse_up'])).toMatchObject([
    { type: 'mouse_down', button: 2, x: 0.5, y: 0.5 },
    { type: 'mouse_down', button: 0, x: 0.5, y: 0.5 },
    { type: 'mouse_up', button: 0, x: 0.5, y: 0.5 },
    { type: 'mouse_up', button: 2, x: 0.5, y: 0.5 },
  ]);
  // Clicks with a position must stay in order with the moves around them.
  expect(await inputMessages(page, ['mouse_down', 'mouse_up'], true)).toEqual([]);

  const prevented = await surface.evaluate((element) =>
    [
      new MouseEvent('contextmenu', { bubbles: true, button: 2, cancelable: true }),
      new MouseEvent('mousedown', { bubbles: true, button: 3, cancelable: true }),
      new MouseEvent('mouseup', { bubbles: true, button: 4, cancelable: true }),
      new MouseEvent('mousedown', { bubbles: true, button: 0, cancelable: true }),
    ].map((event) => !element.dispatchEvent(event)),
  );
  expect(prevented).toEqual([true, true, true, false]);
});

test.describe('v2 paste', () => {
  const paste = (page: Page) => page.getByRole('button', { name: 'Paste text' });
  const notice = (page: Page) => page.locator('.stream-surface__notice');

  async function copyOnThisDevice(page: Page, text: string) {
    await page.context().grantPermissions(['clipboard-read', 'clipboard-write']);
    await page.evaluate((text) => navigator.clipboard.writeText(text), text);
  }

  test('types the clipboard on the host from the button and the shortcut', async ({ page }) => {
    await startStream(page);
    await copyOnThisDevice(page, 'Grüße 😀\nsecond line');
    await paste(page).click();
    await expect
      .poll(() => inputMessages(page, ['text'], true))
      .toEqual([{ type: 'text', text: 'Grüße 😀\nsecond line' }]);
    await expect(page.locator('.stream-surface')).toBeFocused();

    await page.keyboard.down('Control');
    await page.keyboard.down('Alt');
    await page.keyboard.down('Shift');
    await page.keyboard.press('V');
    await expect.poll(() => inputMessages(page, ['text'])).toHaveLength(2);
    await page.keyboard.up('Shift');
    await page.keyboard.up('Alt');
    await page.keyboard.up('Control');
    // Held modifiers are released before the text, in order on the same channel.
    const sent = await inputMessages(page, ['key_down', 'key_up', 'text'], true);
    const beforeText = sent.slice(1, sent.map((message) => message.type).lastIndexOf('text'));
    expect(beforeText.map((message) => `${message.type} ${message.code}`)).toEqual([
      'key_down ControlLeft',
      'key_down AltLeft',
      'key_down ShiftLeft',
      'key_up ControlLeft',
      'key_up AltLeft',
      'key_up ShiftLeft',
    ]);
  });

  test('says why nothing was pasted', async ({ page }) => {
    await startStream(page);
    await page.context().clearPermissions();
    await page.evaluate(() => {
      navigator.clipboard.readText = () => Promise.reject(new DOMException('', 'NotAllowedError'));
    });
    await paste(page).click();
    await expect(notice(page)).toContainText('did not allow access to the clipboard');
    await page.evaluate(() => {
      navigator.clipboard.readText = () => Promise.resolve('');
    });
    await paste(page).click();
    await expect(notice(page)).toContainText('no text to paste');
    await page.evaluate(() => {
      navigator.clipboard.readText = () => Promise.resolve('x'.repeat(10_001));
    });
    await paste(page).click();
    await expect(notice(page)).toContainText('at most 10,000 characters');
    expect(await inputMessages(page, ['text'])).toEqual([]);
  });
});

test.describe('v2 on-screen keyboard', () => {
  test.use({ hasTouch: true, viewport: { width: 390, height: 844 } });

  const field = (page: Page) => page.getByRole('textbox', { name: 'Type on the host' });
  const extraKeys = (page: Page) => page.getByRole('group', { name: 'Extra keys' });
  const typed = async (page: Page) =>
    (await inputMessages(page, ['key_down', 'key_up', 'text'], true)).map((message) =>
      message.type === 'text'
        ? message.text
        : `${message.type === 'key_down' ? '+' : '-'}${message.code}`,
    );

  test('types text, corrections, and extra keys on the host', async ({ page }) => {
    await startStream(page);
    await page.getByRole('button', { name: 'Keyboard' }).tap();
    await expect(field(page)).toBeFocused();
    await expect(extraKeys(page)).toBeVisible();

    await page.keyboard.insertText('teh');
    // What autocorrect does: replace the word that was just typed.
    await field(page).evaluate((element: HTMLTextAreaElement) => {
      element.setRangeText('the ', element.value.length - 3, element.value.length, 'end');
      element.dispatchEvent(new InputEvent('input', { inputType: 'insertReplacementText' }));
    });
    expect(await typed(page)).toEqual(['teh', '+Backspace', '-Backspace', '+Backspace', 'he ']);
    await expect.poll(async () => (await typed(page)).at(-1)).toBe('-Backspace');

    // Backspace and Enter work with nothing typed, however often they are pressed.
    const before = (await typed(page)).length;
    for (let press = 0; press < 45; press += 1) await page.keyboard.press('Backspace');
    await expect.poll(async () => (await typed(page)).length - before).toBe(90);
    await page.keyboard.press('Enter');
    expect((await typed(page)).at(-1)).toBe('\n');

    const count = (await typed(page)).length;
    await extraKeys(page).getByRole('button', { name: 'Esc', exact: true }).tap();
    await expect(field(page)).toBeFocused();
    await expect.poll(async () => (await typed(page)).slice(count)).toEqual(['+Escape', '-Escape']);
  });

  test('follows words that a phone keyboard composes and corrects', async ({ page }) => {
    await startStream(page);
    await page.getByRole('button', { name: 'Keyboard' }).tap();
    const phone = await page.context().newCDPSession(page);
    const compose = (text: string) =>
      phone.send('Input.imeSetComposition', {
        selectionEnd: text.length,
        selectionStart: text.length,
        text,
      });
    const commit = (text: string) => phone.send('Input.insertText', { text });
    for (const word of ['h', 'he', 'hel', 'helo']) await compose(word);
    expect(await typed(page)).toEqual(['h', 'e', 'l', 'o']);
    // The keyboard corrects the word when the space bar ends it.
    await commit('hello');
    await commit(' ');
    await expect
      .poll(() => typed(page))
      .toEqual(['h', 'e', 'l', 'o', '+Backspace', 'lo', ' ', '-Backspace']);

    // An armed modifier turns the first composed letter into a shortcut, and
    // the letter must not be typed again when the next word begins.
    const count = (await typed(page)).length;
    await extraKeys(page).getByRole('button', { name: 'Ctrl', exact: true }).tap();
    await compose('a');
    await expect.poll(async () => (await typed(page)).slice(count)).toEqual(['+KeyA', '-KeyA']);
    await compose('b');
    await commit('b');
    expect((await typed(page)).slice(count + 2)).toEqual(['b']);
  });

  test('sticky modifiers apply to the next key only', async ({ page }) => {
    await startStream(page);
    await page.getByRole('button', { name: 'Keyboard' }).tap();
    const ctrl = extraKeys(page).getByRole('button', { name: 'Ctrl', exact: true });
    await ctrl.tap();
    await expect(ctrl).toHaveAttribute('aria-pressed', 'true');
    await page.keyboard.insertText('c');
    await expect(ctrl).toHaveAttribute('aria-pressed', 'false');
    await page.keyboard.insertText('c');
    await extraKeys(page).getByRole('button', { name: 'Shift', exact: true }).tap();
    await extraKeys(page).getByRole('button', { name: 'Left arrow' }).tap();
    await expect.poll(() => typed(page)).toContain('-ArrowLeft');
    expect(await inputMessages(page, ['key_down', 'text'])).toMatchObject([
      { type: 'key_down', code: 'KeyC', modifiers: { alt: false, ctrl: true, shift: false } },
      { type: 'text', text: 'c' },
      { type: 'key_down', code: 'ArrowLeft', modifiers: { ctrl: false, shift: true } },
    ]);
  });

  test('stays open while tapping the stream and closes when dismissed', async ({ page }) => {
    await startStream(page);
    await page.getByRole('button', { name: 'Keyboard' }).tap();
    const video = page.locator('.stream-surface video');
    const bounds = (await video.boundingBox())!;
    await page.touchscreen.tap(bounds.x + bounds.width / 2, bounds.y + bounds.height / 2);
    expect(await inputMessages(page, ['mouse_down', 'mouse_up'])).toHaveLength(2);
    await expect(field(page)).toBeFocused();
    await extraKeys(page).getByRole('button', { name: 'Hide keyboard' }).tap();
    await expect(extraKeys(page)).toBeHidden();
    await expect(field(page)).not.toBeFocused();

    await page.getByRole('button', { name: 'Keyboard' }).tap();
    await expect(extraKeys(page)).toBeVisible();
    // The phone's own Done key only takes the focus away.
    await field(page).blur();
    await expect(extraKeys(page)).toBeHidden();
    await page.getByRole('button', { name: 'Keyboard' }).tap();
    await page.getByRole('checkbox', { name: 'Forward browser input' }).uncheck();
    await expect(extraKeys(page)).toBeHidden();
  });

  test('keeps the video and the keys above the keyboard in fullscreen', async ({ page }) => {
    await page.addInitScript(() => {
      const viewport = Object.assign(new EventTarget(), {
        height: 844,
        offsetLeft: 0,
        offsetTop: 0,
        scale: 1,
        width: 390,
      });
      Object.defineProperty(window, 'visualViewport', { configurable: true, value: viewport });
    });
    await startStream(page, { rejectFullscreen: true });
    await page.getByRole('button', { name: 'Fullscreen', exact: true }).tap();
    const surface = page.locator('.stream-surface--pseudo-fullscreen');
    await surface.getByRole('button', { name: 'Keyboard' }).tap();
    await expect(extraKeys(page)).toBeVisible();
    // The field stays at the top, so that browsers have no reason to pan the page.
    expect((await field(page).boundingBox())!.y).toBe(0);
    await page.evaluate(() => {
      const viewport = window.visualViewport as unknown as { height: number } & EventTarget;
      viewport.height = 500;
      viewport.dispatchEvent(new Event('resize'));
    });
    await expect
      .poll(async () => {
        const keys = (await extraKeys(page).boundingBox())!;
        return Math.round(keys.y + keys.height);
      })
      .toBe(500);
    const keys = (await extraKeys(page).boundingBox())!;
    const video = (await page.locator('.stream-surface video').boundingBox())!;
    expect(Math.round(video.y + video.height)).toBeLessThanOrEqual(Math.round(keys.y));
    expect(video.height).toBeGreaterThan(300);
  });
});
