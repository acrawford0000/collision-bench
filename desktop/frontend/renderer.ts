export const headerFloats = 12
export const strideFloats = 6

const vertexSource = `#version 300 es
  layout(location=0) in vec2 aPosition;
  layout(location=1) in float aRadius;
  layout(location=2) in vec2 aAxis;
  layout(location=3) in float aShape;
  layout(location=4) in vec2 aPreviousPosition;
  layout(location=5) in vec2 aPreviousAxis;
  uniform float uBlend;
  uniform float uWorld;
  uniform float uPixels;
  uniform float uDpr;
  uniform float uMaxPoint;
  flat out vec2 vAxis;
  flat out int vShape;
  flat out float vRadius;
  flat out float vSize;
  void main() {
    vec2 position = mix(aPreviousPosition, aPosition, uBlend);
    gl_Position = vec4(2.0 * position.x / uWorld - 1.0, 1.0 - 2.0 * position.y / uWorld, 0.0, 1.0);
    vRadius = min(max(aRadius * uPixels / uWorld, 1.35 * uDpr), uMaxPoint * 0.5 - 1.5);
    vSize = ceil((vRadius + 1.25) * 2.0);
    gl_PointSize = vSize;
    vShape = int(aShape);
    vec2 axis = mix(aPreviousAxis, aAxis, uBlend);
    vAxis = dot(axis, axis) > 0.002 ? normalize(axis) : aAxis;
  }`

const fragmentSource = `#version 300 es
  precision highp float;
  flat in vec2 vAxis;
  flat in int vShape;
  flat in float vRadius;
  flat in float vSize;
  out vec4 frag;
  void main() {
    vec2 p = (gl_PointCoord - 0.5) * vSize / vRadius;
    vec2 q = vec2(dot(p, vAxis), dot(p, vec2(-vAxis.y, vAxis.x)));
    int kind = vShape % 3;
    float sdf = length(p) - 1.0;
    vec3 shade = vec3(0.38, 0.85, 0.68);
    if (kind == 1) {
      vec2 d = abs(q) - vec2(0.86, 0.51);
      sdf = max(d.x, d.y);
      shade = vec3(0.66, 0.62, 0.99);
    } else if (kind == 2) {
      sdf = max(q.y, 0.8660254 * abs(q.x) - 0.5 * q.y) - 0.5;
      shade = vec3(0.96, 0.69, 0.41);
    }
    float soft = 0.9 / vRadius;
    float alpha = 1.0 - smoothstep(-soft, soft, sdf);
    if (vShape >= 3) {
      shade = vec3(1.0, 0.99, 0.87);
      alpha = max(alpha, 1.0 - smoothstep(soft, 2.0 * soft, sdf));
    } else {
      shade *= 0.84 + 0.16 * clamp((-sdf * vRadius) / 3.0, 0.0, 1.0);
    }
    frag = vec4(shade, alpha);
  }`

export type Renderer = {
  kind: string
  resize: (cssPx: number) => void
  draw: (frame: Float32Array | undefined, blend: number) => void
  destroy: () => void
}

export function createRenderer(canvas: HTMLCanvasElement): Renderer {
  const gl = canvas.getContext('webgl2', { alpha: true, antialias: false, premultipliedAlpha: false })
  if (!gl) return createCanvasRenderer(canvas)
  const vertex = compile(gl, gl.VERTEX_SHADER, vertexSource)
  const fragment = compile(gl, gl.FRAGMENT_SHADER, fragmentSource)
  const program = gl.createProgram()!
  gl.attachShader(program, vertex)
  gl.attachShader(program, fragment)
  gl.linkProgram(program)
  gl.deleteShader(vertex)
  gl.deleteShader(fragment)
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(program) ?? 'WebGL link failed.')

  const buffers = [gl.createBuffer(), gl.createBuffer()]
  const bytes = strideFloats * Float32Array.BYTES_PER_ELEMENT
  const vaos = buffers.map((buffer, index) => {
    const vao = gl.createVertexArray()
    gl.bindVertexArray(vao)
    gl.bindBuffer(gl.ARRAY_BUFFER, buffer)
    for (const [location, size, offset] of [[0, 2, 0], [1, 1, 8], [2, 2, 12], [3, 1, 20]]) {
      gl.enableVertexAttribArray(location)
      gl.vertexAttribPointer(location, size, gl.FLOAT, false, bytes, offset)
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, buffers[index ^ 1])
    for (const [location, offset] of [[4, 0], [5, 12]]) {
      gl.enableVertexAttribArray(location)
      gl.vertexAttribPointer(location, 2, gl.FLOAT, false, bytes, offset)
    }
    return vao
  })
  gl.useProgram(program)
  const world = gl.getUniformLocation(program, 'uWorld')
  const blendUniform = gl.getUniformLocation(program, 'uBlend')
  const pixels = gl.getUniformLocation(program, 'uPixels')
  const dprUniform = gl.getUniformLocation(program, 'uDpr')
  const maximum = gl.getParameter(gl.ALIASED_POINT_SIZE_RANGE)[1] as number
  gl.uniform1f(gl.getUniformLocation(program, 'uMaxPoint'), maximum)
  gl.enable(gl.BLEND)
  gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA)
  let capacity = 0
  let uploaded: Float32Array | undefined
  let slot = 0
  let canBlend = false

  return {
    kind: 'WebGL 2',
    resize(cssPx) {
      const dpr = Math.min(window.devicePixelRatio, 2)
      const side = Math.max(1, Math.round(cssPx * dpr))
      if (canvas.width !== side || canvas.height !== side) {
        canvas.width = side
        canvas.height = side
      }
      gl.viewport(0, 0, side, side)
      gl.uniform1f(pixels, side)
      gl.uniform1f(dprUniform, dpr)
    },
    draw(frame, blend) {
      gl.clear(gl.COLOR_BUFFER_BIT)
      if (!frame?.[2]) {
        uploaded = undefined
        return
      }
      if (frame !== uploaded) {
        canBlend = compatible(uploaded, frame)
        const needed = frame[2] * bytes
        if (capacity < needed) {
          capacity = 2 ** Math.ceil(Math.log2(needed))
          for (const buffer of buffers) {
            gl.bindBuffer(gl.ARRAY_BUFFER, buffer)
            gl.bufferData(gl.ARRAY_BUFFER, capacity, gl.DYNAMIC_DRAW)
          }
          canBlend = false
        }
        slot ^= 1
        gl.bindBuffer(gl.ARRAY_BUFFER, buffers[slot])
        gl.bufferSubData(gl.ARRAY_BUFFER, 0, frame, headerFloats)
        gl.uniform1f(world, frame[0])
        uploaded = frame
      }
      gl.bindVertexArray(vaos[slot])
      gl.uniform1f(blendUniform, canBlend ? blend : 1)
      gl.drawArrays(gl.POINTS, 0, frame[2])
    },
    destroy() {
      for (const vao of vaos) gl.deleteVertexArray(vao)
      for (const buffer of buffers) gl.deleteBuffer(buffer)
      gl.deleteProgram(program)
    },
  }
}

function compatible(previous: Float32Array | undefined, current: Float32Array): previous is Float32Array {
  return !!previous && previous[0] === current[0] && previous[1] === current[1] &&
    previous[2] === current[2] && previous[9] < current[9]
}

function compile(gl: WebGL2RenderingContext, type: number, text: string) {
  const shader = gl.createShader(type)!
  gl.shaderSource(shader, text)
  gl.compileShader(shader)
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
    throw new Error(gl.getShaderInfoLog(shader) ?? 'WebGL shader compilation failed.')
  }
  return shader
}

function createCanvasRenderer(canvas: HTMLCanvasElement): Renderer {
  const ctx = canvas.getContext('2d', { alpha: true })
  if (!ctx) throw new Error('The webview has no usable canvas renderer.')
  const colors = ['#62d9ad', '#a89efa', '#f4b36a', '#fff9d4']
  const arc = 2 * Math.PI
  let current: Float32Array | undefined
  let previous: Float32Array | undefined
  return {
    kind: 'Canvas 2D',
    resize(cssPx) {
      canvas.width = canvas.height = Math.max(1, Math.round(cssPx))
    },
    draw(frame, blend) {
      ctx.clearRect(0, 0, canvas.width, canvas.height)
      if (frame !== current) {
        previous = frame && compatible(current, frame) ? current : undefined
        current = frame
      }
      if (!frame?.[2]) return
      const scale = canvas.width / frame[0]
      for (let i = headerFloats; i < frame.length; i += strideFloats) {
        let x = frame[i], y = frame[i + 1], c = frame[i + 3], s = frame[i + 4]
        const type = frame[i + 5], size = Math.max(frame[i + 2] * scale, 1.35)
        if (previous && blend < 1) {
          x = previous[i] + (x - previous[i]) * blend
          y = previous[i + 1] + (y - previous[i + 1]) * blend
          const axisX = previous[i + 3] + (c - previous[i + 3]) * blend
          const axisY = previous[i + 4] + (s - previous[i + 4]) * blend
          const length = Math.hypot(axisX, axisY)
          if (length > 0.045) { c = axisX / length; s = axisY / length }
        }
        ctx.setTransform(c * size, s * size, -s * size, c * size, x * scale, y * scale)
        ctx.fillStyle = colors[Math.min(type, 3)]
        ctx.beginPath()
        switch (type % 3) {
          case 0: ctx.arc(0, 0, 1, 0, arc); break
          case 1: ctx.rect(-0.86, -0.51, 1.72, 1.02); break
          case 2:
            ctx.moveTo(0, -1)
            ctx.lineTo(0.8660254, 0.5)
            ctx.lineTo(-0.8660254, 0.5)
            ctx.closePath()
        }
        ctx.fill()
      }
      ctx.resetTransform()
    },
    destroy() {},
  }
}
