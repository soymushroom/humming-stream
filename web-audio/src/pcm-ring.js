// Positions stay integer and exact even after Number's 53-bit precision limit.
export class PcmRing {
  constructor(capacityFrames, minimumPosition = null) {
    if (!Number.isSafeInteger(capacityFrames) || capacityFrames < 1) throw new RangeError("Invalid capacity");
    if (minimumPosition !== null && (typeof minimumPosition !== "bigint" || minimumPosition < 0n)) throw new RangeError("Invalid minimum position");
    this.capacity = capacityFrames;
    this.positions = new BigUint64Array(capacityFrames);
    this.left = new Float32Array(capacityFrames);
    this.right = new Float32Array(capacityFrames);
    this.head = 0;
    this.length = 0;
    this.position = null;
    this.minimumPosition = minimumPosition;
    this.lastEnd = null;
    this.emptyFrames = 0;
  }

  push(start, samples) {
    const count = samples.length / 2;
    if (typeof start !== "bigint" || start < 0n || start + BigInt(count) > 2n ** 64n ||
        !Number.isInteger(count) || count === 0 || (this.lastEnd !== null && start < this.lastEnd)) {
      throw new Error("Invalid or overlapping PCM block");
    }
    const end = start + BigInt(count);
    const position = this.position ?? (this.minimumPosition !== null && this.minimumPosition > start ? this.minimumPosition : start);
    const skip = position > start ? Number((position < end ? position : end) - start) : 0;
    if (count - skip > this.capacity - this.length) throw new Error("PCM ring capacity exceeded");
    this.lastEnd = end;
    if (this.position === null) this.position = position;
    for (let i = skip; i < count; i++) {
      const slot = (this.head + this.length) % this.capacity;
      this.positions[slot] = start + BigInt(i);
      this.left[slot] = samples[2 * i];
      this.right[slot] = samples[2 * i + 1];
      this.length++;
    }
  }

  render(left, right, underrunLimit = Infinity) {
    left.fill(0);
    right.fill(0);
    if (this.position === null) return false;
    for (let i = 0; i < left.length; i++) {
      if (this.length) this.emptyFrames = 0;
      else this.emptyFrames++;
      if (this.length && this.positions[this.head] === this.position) {
        left[i] = this.left[this.head];
        right[i] = this.right[this.head];
        this.head = (this.head + 1) % this.capacity;
        this.length--;
      }
      this.position++;
      if (this.emptyFrames >= underrunLimit) return true;
    }
    return false;
  }
}
