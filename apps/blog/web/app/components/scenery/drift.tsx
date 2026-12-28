import { cn } from '~/lib/utils'

// What drifts over the day painting: leaves off the tree, smoke from the chimney, dust in the sunlight.
// HTML and not in the SVG of painting.tsx: each moves by transform and opacity alone, which the browser
// does without painting again. Placed in the painting's pixels, in a box that covers the window the way
// the background does. The motions in scenery.css; not there at all for "reduce motion"

interface Leaf {
  // Where it leaves the tree
  x: number
  y: number
  // How far it goes before it is gone, in painting pixels
  dx: number
  dy: number
  size: number
  // Lit by the sun, or in the shade of the tree
  lit?: boolean
}

interface DriftScene {
  width: number
  height: number
  leaves: Leaf[]
  chimney: { x: number; y: number; size: number }
  motes: { x: number; y: number }[]
}

const scenes: Record<'wide' | 'tall', DriftScene> = {
  wide: {
    width: 1024,
    height: 572,
    leaves: [
      { x: 300, y: 235, dx: 120, dy: 190, size: 12 },
      { x: 420, y: 225, dx: 150, dy: 230, size: 11, lit: true },
      { x: 345, y: 215, dx: 90, dy: 170, size: 9 },
      { x: 560, y: 250, dx: 190, dy: 200, size: 12, lit: true },
      { x: 275, y: 205, dx: 80, dy: 200, size: 11 },
      { x: 600, y: 215, dx: 230, dy: 230, size: 11 },
      { x: 390, y: 240, dx: 170, dy: 250, size: 14 },
      { x: 510, y: 235, dx: 140, dy: 210, size: 9, lit: true },
      { x: 320, y: 225, dx: 200, dy: 230, size: 10, lit: true },
      { x: 450, y: 210, dx: 110, dy: 240, size: 11 },
    ],
    chimney: { x: 389, y: 268, size: 24 },
    motes: [
      { x: 505, y: 330 },
      { x: 545, y: 300 },
      { x: 580, y: 345 },
      { x: 455, y: 430 },
      { x: 480, y: 460 },
      { x: 525, y: 390 },
    ],
  },
  tall: {
    width: 572,
    height: 1024,
    leaves: [
      { x: 95, y: 490, dx: 90, dy: 250, size: 15 },
      { x: 240, y: 480, dx: 130, dy: 300, size: 14, lit: true },
      { x: 160, y: 480, dx: 100, dy: 230, size: 12 },
      { x: 450, y: 520, dx: 100, dy: 230, size: 15, lit: true },
      { x: 400, y: 500, dx: 120, dy: 260, size: 12 },
      { x: 70, y: 440, dx: 110, dy: 280, size: 12 },
    ],
    chimney: { x: 222, y: 526, size: 32 },
    motes: [
      { x: 395, y: 600 },
      { x: 430, y: 560 },
      { x: 310, y: 740 },
      { x: 340, y: 780 },
      { x: 405, y: 680 },
    ],
  },
}

const puffs = [0, 1, 2, 3, 4]

export function Drift({ shape, className }: { shape: 'wide' | 'tall'; className: string }) {
  const scene = scenes[shape]
  const at = (x: number, y: number) => ({ left: `${(x / scene.width) * 100}%`, top: `${(y / scene.height) * 100}%` })
  // Painting pixels as a length: the box is a container, 100cqw its width
  const px = (length: number) => `${(length / scene.width) * 100}cqw`
  return (
    <div
      className={cn('scenery-drift scenery-day-only', className)}
      style={{ '--painting-ratio': scene.width / scene.height } as React.CSSProperties}
    >
      {puffs.map((i) => (
        <span
          key={i}
          className="scenery-smoke"
          style={
            {
              ...at(scene.chimney.x, scene.chimney.y),
              '--size': px(scene.chimney.size),
              animationDelay: `${i * -2}s`,
            } as React.CSSProperties
          }
        />
      ))}
      <div className="scenery-loose">
        {scene.motes.map((mote, i) => (
          <span
            key={i}
            className="scenery-mote"
            style={{ ...at(mote.x, mote.y), animationDuration: `${7 + ((i * 1.7) % 4)}s`, animationDelay: `${i * -2.3}s` }}
          />
        ))}
        {scene.leaves.map((leaf, i) => (
          <span
            key={i}
            className="scenery-leaf"
            // Each at its own pace, already on its way when the page opens
            style={
              {
                ...at(leaf.x, leaf.y),
                '--dx': px(leaf.dx),
                '--dy': px(leaf.dy),
                '--size': px(leaf.size),
                '--sway': px(leaf.size * 1.6),
                animationDuration: `${13 + ((i * 2.3) % 7)}s`,
                animationDelay: `${i * -4.1}s`,
              } as React.CSSProperties
            }
          >
            <span style={{ animationDuration: `${2.4 + ((i * 0.5) % 1.3)}s` }}>
              <svg viewBox="0 0 10 10" className={leaf.lit ? 'text-(--leaf-lit)' : 'text-(--leaf)'}>
                <path d="M0 9C0 3 4 0 10 0C10 6 7 10 1.5 8.5Z" fill="currentColor" />
              </svg>
            </span>
          </span>
        ))}
      </div>
    </div>
  )
}
