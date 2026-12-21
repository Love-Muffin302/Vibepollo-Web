/**
 * Mouse capture (pointer lock) for the browser stream.
 *
 * First-person games read raw mouse movement instead of a cursor position, so
 * a captured mouse reports how far it moved and has no coordinates.
 */

const deltaLimit = 32_767;

/** Bits of `PointerEvent.buttons`, with the `button` number each one stands for. */
const buttonBits: ReadonlyArray<readonly [bit: number, button: number]> = [
  [1, 0],
  [4, 1],
  [2, 2],
  [8, 3],
  [16, 4],
];

/** Lists the `button` numbers that a `buttons` bitmask reports as held. */
export function heldMouseButtons(buttons: number): number[] {
  return buttonBits.filter(([bit]) => (buttons & bit) !== 0).map(([, button]) => button);
}

/**
 * Turns pointer-lock movement into the whole steps the host accepts.
 *
 * Browsers can report fractions of a pixel. The remainder carries over to the
 * next event so that slow, precise aiming is not rounded away.
 */
export class RelativeMouseMotion {
  private remainderX = 0;
  private remainderY = 0;

  take(movementX: number, movementY: number): { dx: number; dy: number } | null {
    const totalX = this.remainderX + movementX;
    const totalY = this.remainderY + movementY;
    const dx = Math.trunc(totalX);
    const dy = Math.trunc(totalY);
    this.remainderX = totalX - dx;
    this.remainderY = totalY - dy;
    if (dx === 0 && dy === 0) return null;
    return { dx: clampDelta(dx), dy: clampDelta(dy) };
  }

  reset(): void {
    this.remainderX = 0;
    this.remainderY = 0;
  }
}

function clampDelta(value: number): number {
  return Math.min(deltaLimit, Math.max(-deltaLimit, value));
}

export function mouseCaptureSupported(): boolean {
  return typeof Element !== 'undefined' && 'requestPointerLock' in Element.prototype;
}

/** Captures the mouse, or rejects when the browser refuses. */
export async function requestMouseCapture(element: HTMLElement): Promise<void> {
  try {
    // Skip this computer's mouse acceleration: the host applies its own.
    await lockPointer(element, { unadjustedMovement: true });
  } catch (error) {
    if ((error as { name?: string } | null)?.name !== 'NotSupportedError') throw error;
    await lockPointer(element);
  }
}

async function lockPointer(element: HTMLElement, options?: PointerLockOptions): Promise<void> {
  const request = element.requestPointerLock(options) as Promise<void> | undefined;
  if (request) return request;

  // Older browsers return nothing and report the outcome through events.
  await new Promise<void>((resolve, reject) => {
    const settle = (event: Event): void => {
      document.removeEventListener('pointerlockchange', settle);
      document.removeEventListener('pointerlockerror', settle);
      if (event.type === 'pointerlockchange') resolve();
      else reject(new Error('Pointer lock was refused.'));
    };
    document.addEventListener('pointerlockchange', settle);
    document.addEventListener('pointerlockerror', settle);
  });
}
