export const headerFloats = 12
export const strideFloats = 6

const tickOffset = 9 * Float32Array.BYTES_PER_ELEMENT
const revisionOffset = 10 * Float32Array.BYTES_PER_ELEMENT
const versionOffset = 11 * Float32Array.BYTES_PER_ELEMENT
const integerTickVersion = 1

export function readFrame(bytes: ArrayBuffer, limit = Infinity, after?: number) {
  if (bytes.byteLength < headerFloats * Float32Array.BYTES_PER_ELEMENT ||
      bytes.byteLength % Float32Array.BYTES_PER_ELEMENT !== 0) {
    throw new Error('The native backend returned an invalid frame.')
  }
  const values = new Float32Array(bytes)
  const words = new DataView(bytes)
  const revision = words.getUint32(revisionOffset, true)
  const hasPoses = values.length > headerFloats
  const shown = values[2]
  if (!Number.isInteger(shown) || shown < 0 || shown > limit ||
      (hasPoses ? shown === 0 || values.length !== headerFloats + shown * strideFloats : shown > 0 && revision !== after)) {
    throw new Error('The native backend returned an invalid frame.')
  }
  const tick = words.getUint32(versionOffset, true) === integerTickVersion
    ? words.getUint32(tickOffset, true)
    : words.getFloat32(tickOffset, true)
  return { values, tick, revision, hasPoses }
}
