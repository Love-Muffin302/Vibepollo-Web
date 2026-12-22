import assert from 'node:assert/strict';
import test from 'node:test';
import {
  heldMouseButtons,
  RelativeMouseMotion,
  requestMouseCapture,
} from '../utils/webrtc/mouseCapture.ts';
import {
  isStreamShortcut,
  keyPressForCharacter,
  textPlaceholder,
  TypedTextTracker,
} from '../utils/webrtc/textInput.ts';

const noModifiers = { alt: false, ctrl: false, meta: false, shift: false };

/** Applies each new field value to a simulated host text box whose caret stays at the end. */
function typeOnHost(steps: string[]): string {
  const tracker = new TypedTextTracker();
  let host: string[] = [];
  for (const step of steps) {
    const { backspaces, text } = tracker.update(step);
    host = [...host.slice(0, Math.max(0, host.length - backspaces)), ...text];
  }
  return host.join('');
}

test('mouse movement keeps fractions and never exceeds what the host accepts', () => {
  const motion = new RelativeMouseMotion();
  assert.deepEqual(motion.take(12, -7), { dx: 12, dy: -7 });
  assert.equal(motion.take(0, 0), null);
  assert.equal(motion.take(0.4, -0.4), null);
  assert.equal(motion.take(0.4, -0.4), null);
  assert.deepEqual(motion.take(0.4, -0.4), { dx: 1, dy: -1 });
  assert.deepEqual(motion.take(1e9, -1e9), { dx: 32_767, dy: -32_767 });
  motion.take(0.9, 0.9);
  motion.reset();
  assert.equal(motion.take(0.2, 0.2), null);

  let total = 0;
  for (let step = 0; step < 1000; step += 1) total += motion.take(0.3, 0)?.dx ?? 0;
  assert.ok(Math.abs(total - 300) <= 1, `1000 steps of 0.3 moved ${total}`);
});

test('the buttons bitmask uses the same numbers as button events', () => {
  assert.deepEqual(heldMouseButtons(0), []);
  assert.deepEqual(heldMouseButtons(1), [0]);
  assert.deepEqual(heldMouseButtons(2), [2]);
  assert.deepEqual(heldMouseButtons(4), [1]);
  assert.deepEqual(heldMouseButtons(8), [3]);
  assert.deepEqual(heldMouseButtons(16), [4]);
  assert.deepEqual(heldMouseButtons(3).sort(), [0, 2]);
});

test('mouse capture retries without raw movement only when that is unsupported', async () => {
  const attempt = async (failures: (string | undefined)[]) => {
    const requests: unknown[] = [];
    const element = {
      requestPointerLock: async (options?: unknown) => {
        requests.push(options);
        const name = failures.shift();
        if (name) throw Object.assign(new Error(name), { name });
      },
    } as unknown as HTMLElement;
    const outcome = await requestMouseCapture(element).then(
      () => 'captured',
      (error: Error) => error.name,
    );
    return { outcome, requests };
  };
  const raw = { unadjustedMovement: true };
  assert.deepEqual(await attempt([undefined]), { outcome: 'captured', requests: [raw] });
  assert.deepEqual(await attempt(['NotSupportedError']), {
    outcome: 'captured',
    requests: [raw, undefined],
  });
  assert.deepEqual(await attempt(['SecurityError']), { outcome: 'SecurityError', requests: [raw] });
});

test('mouse capture waits for the outcome in browsers that return no promise', async () => {
  const target = new EventTarget();
  const scope = globalThis as { document?: unknown };
  scope.document = target;
  try {
    for (const [type, expected] of [
      ['pointerlockchange', 'captured'],
      ['pointerlockerror', 'refused'],
    ]) {
      const element = {
        requestPointerLock: () => {
          setTimeout(() => target.dispatchEvent(new Event(type)), 0);
        },
      } as unknown as HTMLElement;
      const outcome = await requestMouseCapture(element).then(
        () => 'captured',
        () => 'refused',
      );
      assert.equal(outcome, expected);
    }
  } finally {
    delete scope.document;
  }
});

test('plain typing sends each new character once', () => {
  const tracker = new TypedTextTracker();
  assert.deepEqual(tracker.update(`${textPlaceholder}h`), { backspaces: 0, text: 'h' });
  assert.deepEqual(tracker.update(`${textPlaceholder}hi`), { backspaces: 0, text: 'i' });
  assert.deepEqual(tracker.update(`${textPlaceholder}hi`), { backspaces: 0, text: '' });
  assert.deepEqual(tracker.update(`${textPlaceholder}h`), { backspaces: 1, text: '' });
  assert.equal(tracker.stale, false);
});

test('autocorrect, suggestions, and swipe typing end with the right text on the host', () => {
  const field = (text: string) => textPlaceholder + text;
  assert.equal(typeOnHost([field('t'), field('te'), field('teh'), field('the ')]), 'the ');
  assert.equal(typeOnHost([field('hello'), field('hello '), field('hello. ')]), 'hello. ');
  assert.equal(typeOnHost([field('teh cat'), field('the cat')]), 'the cat');
  // Composing Japanese: kana first, then the chosen kanji.
  assert.equal(typeOnHost([field('に'), field('にほ'), field('にほん'), field('日本')]), '日本');
  // The caret was moved inside typed text before typing or deleting there.
  assert.equal(typeOnHost([field('hello'), field('heXllo'), field('hXllo')]), 'hXllo');
});

test('an emoji counts as one character and is never split', () => {
  const field = (text: string) => textPlaceholder + text;
  const tracker = new TypedTextTracker();
  tracker.update(field('a😀'));
  // These two emoji share their first code unit.
  assert.deepEqual(tracker.update(field('a😁')), { backspaces: 1, text: '😁' });
  assert.deepEqual(tracker.update(field('a')), { backspaces: 1, text: '' });
});

test('Backspace works with nothing typed and never sends the placeholder', () => {
  const tracker = new TypedTextTracker();
  let value = textPlaceholder;
  for (let presses = 0; presses < 30; presses += 1) {
    value = value.slice(0, -1);
    assert.deepEqual(tracker.update(value), { backspaces: 1, text: '' });
    assert.equal(tracker.stale, false);
  }
  tracker.update(value.slice(0, -1));
  assert.equal(tracker.stale, true);
  assert.equal(tracker.reset(), textPlaceholder);
  assert.equal(tracker.stale, false);

  // Deleting by word can empty the whole field at once, but it is still one key press.
  assert.deepEqual(tracker.update(''), { backspaces: 1, text: '' });
  assert.equal(tracker.stale, true);

  // Deleting a typed word along with the placeholder removes only the word.
  tracker.reset();
  tracker.update(`${textPlaceholder}hi`);
  assert.deepEqual(tracker.update(''), { backspaces: 2, text: '' });

  // Typing with the caret inside the placeholder sends only what was typed.
  tracker.reset();
  const [before, after] = [textPlaceholder.slice(0, 20), textPlaceholder.slice(20)];
  assert.deepEqual(tracker.update(`${before}X${after}`), { backspaces: 0, text: 'X' });
  assert.deepEqual(tracker.update(`${before}XY${after}`), { backspaces: 0, text: 'Y' });
  assert.deepEqual(tracker.update(`${before}Z${after}`), { backspaces: 2, text: 'Z' });
});

test('the field starts over after Enter and after a very long line', () => {
  const tracker = new TypedTextTracker();
  assert.deepEqual(tracker.update(`${textPlaceholder}\n`), { backspaces: 0, text: '\n' });
  assert.equal(tracker.stale, true);
  tracker.reset();
  tracker.update(textPlaceholder + 'x'.repeat(2_000));
  assert.equal(tracker.stale, true);
});

test('characters become keys so that Ctrl, Alt, and Shift can be held with them', () => {
  const ctrl = { ...noModifiers, ctrl: true };
  assert.deepEqual(keyPressForCharacter('c', ctrl), { code: 'KeyC', key: 'c', modifiers: ctrl });
  assert.deepEqual(keyPressForCharacter('C', ctrl)?.modifiers, { ...ctrl, shift: true });
  assert.equal(keyPressForCharacter('7', ctrl)?.code, 'Digit7');
  assert.equal(keyPressForCharacter(' ', ctrl)?.code, 'Space');
  assert.equal(keyPressForCharacter('\n', ctrl)?.code, 'Enter');
  assert.equal(keyPressForCharacter('é', ctrl), null);
  assert.equal(keyPressForCharacter('ab', ctrl), null);
});

test('stream shortcuts follow the letter on the key, whatever the layout', () => {
  const held = { altKey: true, ctrlKey: true, metaKey: false, shiftKey: true };
  assert.equal(isStreamShortcut({ ...held, code: 'KeyZ', key: 'Z' }, 'Z'), true);
  // German keyboards swap Y and Z.
  assert.equal(isStreamShortcut({ ...held, code: 'KeyY', key: 'Z' }, 'Z'), true);
  assert.equal(isStreamShortcut({ ...held, code: 'KeyZ', key: 'Y' }, 'Z'), false);
  // macOS Option and Cyrillic layouts produce another character.
  assert.equal(isStreamShortcut({ ...held, code: 'KeyZ', key: '¸' }, 'Z'), true);
  assert.equal(isStreamShortcut({ ...held, code: 'KeyZ', key: 'Я' }, 'Z'), true);
  assert.equal(isStreamShortcut({ ...held, shiftKey: false, code: 'KeyZ', key: 'z' }, 'Z'), false);
  assert.equal(isStreamShortcut({ ...held, metaKey: true, code: 'KeyZ', key: 'Z' }, 'Z'), false);
});
