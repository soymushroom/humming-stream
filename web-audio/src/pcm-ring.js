// Positions stay integer and exact even after Number's 53-bit precision limit.
export class PcmRing {
  constructor(capacityFrames) {
    if (!Number.isSafeInteger(capacityFrames) || capacityFrames < 1) throw new RangeError("Invalid capacity");
    this.capacity = capacityFrames;
    this.positions = new BigUint64Array(capacityFrames);
    this.left = new Float32Array(capacityFrames);
    this.right = new Float32Array(capacityFrames);
    this.head = 0;
    this.length = 0;
    this.position = null;
    this.lastEnd = null;
  }

  push(start, samples) {
    const count = samples.length / 2;
    if (typeof start !== "bigint" || start < 0n || start + BigInt(count) > 2n ** 64n ||
        !Number.isInteger(count) || count === 0 || (this.lastEnd !== null && start < this.lastEnd)) {
      throw new Error("Invalid or overlapping PCM block");
    }
    const end = start + BigInt(count);
    const skip = this.position !== null && this.position > start
      ? Number((this.position < end ? this.position : end) - start) : 0;
    if (count - skip > this.capacity - this.length) throw new Error("PCM ring capacity exceeded");
    this.lastEnd = end;
    if (this.position === null) this.position = start;
    for (let i = skip; i < count; i++) {
      const slot = (this.head + this.length) % this.capacity;
      this.positions[slot] = start + BigInt(i);
      this.left[slot] = samples[2 * i];
      this.right[slot] = samples[2 * i + 1];
      this.length++;
    }
  }

  render(left, right) {
    left.fill(0);
    right.fill(0);
    if (this.position === null) return;
    for (let i = 0; i < left.length; i++) {
      if (this.length && this.positions[this.head] === this.position) {
        left[i] = this.left[this.head];
        right[i] = this.right[this.head];
        this.head = (this.head + 1) % this.capacity;
        this.length--;
      }
      this.position++;
    }
  }
}
