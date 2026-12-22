import type { InputModifiers } from '@/types/webrtc';

/**
 * Text entry for the browser stream: on-screen keyboards, paste, and shortcuts.
 */

/** One key to press and release on the host. */
export interface StreamKeyPress {
  code: string;
  key: string;
  modifiers: InputModifiers;
}

/** What the host must do to match a change in the on-screen keyboard's text. */
export interface TextEdit {
  backspaces: number;
  text: string;
}

/** The host types text key by key, and nothing can stop a very long paste once it starts. */
export const maxStreamTextLength = 10_000;

/** A space that no keyboard types, so it can be told apart from the user's own text. */
const placeholderCharacter = '\u205f';

/**
 * Keeps the hidden text field from ever being empty, because on-screen
 * keyboards report nothing when Backspace is pressed in an empty field.
 */
export const textPlaceholder = placeholderCharacter.repeat(40);

const shortestPlaceholder = placeholderCharacter.repeat(10);
const longestTrackedText = 1_000;

/**
 * Works out what was typed by comparing the hidden text field before and after.
 *
 * Phone keyboards rewrite whole words for autocorrect, suggestions, and swipe
 * typing, and many report no usable key events, so the text itself is the only
 * reliable source.
 */
export class TypedTextTracker {
  private value = textPlaceholder;

  update(next: string): TextEdit {
    const prefix = commonPrefixLength(this.value, next);
    const removed = this.value.slice(prefix);
    const added = next.slice(prefix);
    this.value = next;

    const removedCharacters = Array.from(withoutPlaceholder(removed)).length;
    // Deleting only the placeholder means Backspace with nothing typed yet.
    const backspacedPlaceholder = removed !== '' && added === '' ? 1 : 0;
    return {
      backspaces: removedCharacters || backspacedPlaceholder,
      text: withoutPlaceholder(added),
    };
  }

  /** Whether to start over with only the placeholder, once no word is being composed. */
  get stale(): boolean {
    return (
      !this.value.startsWith(shortestPlaceholder) ||
      this.value.length > longestTrackedText ||
      this.value.includes('\n')
    );
  }

  reset(): string {
    this.value = textPlaceholder;
    return this.value;
  }
}

function withoutPlaceholder(text: string): string {
  return text.replaceAll(placeholderCharacter, '');
}

function commonPrefixLength(a: string, b: string): number {
  const limit = Math.min(a.length, b.length);
  let length = 0;
  while (length < limit && a[length] === b[length]) length += 1;
  // Never split a character that takes two code units, such as an emoji.
  const last = length > 0 ? a.charCodeAt(length - 1) : 0;
  return last >= 0xd800 && last <= 0xdbff ? length - 1 : length;
}

/** Finds the key for a typed character, so that Ctrl, Alt, or Shift can be held with it. */
export function keyPressForCharacter(
  character: string,
  modifiers: InputModifiers,
): StreamKeyPress | null {
  if (character === '\n') return { code: 'Enter', key: 'Enter', modifiers };
  if (character === ' ') return { code: 'Space', key: ' ', modifiers };
  if (/^[0-9]$/.test(character)) {
    return { code: `Digit${character}`, key: character, modifiers };
  }
  if (!/^[a-z]$/i.test(character)) return null;
  const upper = character.toUpperCase();
  return {
    code: `Key${upper}`,
    key: character,
    modifiers: { ...modifiers, shift: modifiers.shift || character === upper },
  };
}

type KeyDetails = Pick<
  KeyboardEvent,
  'altKey' | 'code' | 'ctrlKey' | 'key' | 'metaKey' | 'shiftKey'
>;

/** Matches Moonlight's Ctrl+Alt+Shift+letter shortcuts on any keyboard layout. */
export function isStreamShortcut(event: KeyDetails, letter: string): boolean {
  if (!event.ctrlKey || !event.altKey || !event.shiftKey || event.metaKey) return false;
  // Alt and non-Latin layouts replace `key`, so fall back to the key's position.
  const pressed = /^[a-z]$/i.test(event.key) ? event.key : event.code.replace(/^Key/, '');
  return pressed.toUpperCase() === letter;
}
