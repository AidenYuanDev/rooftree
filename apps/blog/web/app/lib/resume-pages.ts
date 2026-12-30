// A resume laid out on sheets of A4 (resume.css has their sizes). What starts a sheet is found here and
// marked, data-page-start; the screen moves it down to its sheet, the printer starts a page at it, so
// the PDF turns its pages where the preview does

const mm = 96 / 25.4
const sheetHeight = 297 * mm
const sheetPadding = 13 * mm
// Between two sheets on the screen: --resume-gap
const sheetGap = 8 * mm
// Of the text on a sheet. The printer rounds its lines in its own way: a little to spare
const textHeight = sheetHeight - 2 * sheetPadding - 4

export interface Block {
  top: number
  bottom: number
  // Stays with what comes after it
  heading?: boolean
  // After a "---"
  forced?: boolean
}

// Which blocks start a new sheet, the first one's text starting at start
export function pageStarts(blocks: Block[], start: number, height: number): number[] {
  const starts: number[] = []
  let from = start
  let first = 0
  blocks.forEach((block, index) => {
    const turn = (at: number) => {
      starts.push(at)
      from = blocks[at]!.top
      first = at
    }
    if (block.forced && index > first) turn(index)
    else if (block.bottom - from > height && index > first) {
      let at = index
      while (at - 1 > first && blocks[at - 1]!.heading) at--
      turn(at)
    }
    // Higher than a sheet by itself: it goes on over the next ones
    while (block.bottom - from > height) from += height
  })
  return starts
}

// What a sheet may start with: a list by its items, all else whole
function collect(parent: Element, blocks: (Block & { element: HTMLElement })[]) {
  let forced = false
  for (const element of parent.children as HTMLCollectionOf<HTMLElement>) {
    if (element.tagName === 'HR') {
      forced = true
      continue
    }
    const at = blocks.length
    if (element.matches('ul, ol')) collectList(element, blocks)
    else {
      const { top, bottom } = element.getBoundingClientRect()
      const inner = element.matches('li') ? element.querySelector(':scope > :is(ul, ol)') : null
      blocks.push({ element, top, bottom: inner ? inner.getBoundingClientRect().top : bottom, heading: /^H\d$/.test(element.tagName) })
      if (inner) for (const list of element.querySelectorAll<HTMLElement>(':scope > :is(ul, ol)')) collectList(list, blocks)
    }
    const block = blocks[at]
    if (block && forced) block.forced = true
    if (block) forced = false
  }
}

// Before its first item is before the list
function collectList(list: HTMLElement, blocks: (Block & { element: HTMLElement })[]) {
  const at = blocks.length
  collect(list, blocks)
  const item = blocks[at]
  if (item) item.element = list
}

// Marks what starts a sheet and returns how many there are. Measured on a copy in full size: the resume
// itself may be hidden, scaled down or in a phone's width
export function paginate(sheet: HTMLElement): number {
  const clear = (root: HTMLElement) => {
    for (const element of root.querySelectorAll<HTMLElement>('[data-page-start]')) {
      delete element.dataset.pageStart
      element.style.removeProperty('--resume-turn')
    }
  }
  clear(sheet)
  const box = document.createElement('div')
  box.className = 'resume-measure'
  box.inert = true
  const copy = sheet.cloneNode(true) as HTMLElement
  delete copy.dataset.flow
  copy.style.removeProperty('--resume-zoom')
  box.append(copy)
  document.body.append(box)
  try {
    const body = copy.querySelector('.resume-body')
    const top = copy.getBoundingClientRect().top
    if (!body) return 1
    const blocks: (Block & { element: HTMLElement })[] = []
    collect(body, blocks)
    const starts = pageStarts(blocks, top + sheetPadding, textHeight).map((index) => blocks[index]!.element)
    const own = [...sheet.querySelectorAll<HTMLElement>('.resume-body *')]
    const copied = [...copy.querySelectorAll<HTMLElement>('.resume-body *')]
    const places = starts.map((element) => copied.indexOf(element))
    // Each one down to its sheet; a block higher than a sheet may have used up some already
    let page = 0
    starts.forEach((element, index) => {
      const down = () => element.getBoundingClientRect().top - top
      element.dataset.pageStart = ''
      element.style.setProperty('--resume-turn', '0px')
      const natural = down()
      const target = (at: number) => at * (sheetHeight + sheetGap) + sheetPadding
      page++
      while (target(page) < natural) page++
      let turn = target(page) - natural
      element.style.setProperty('--resume-turn', `${turn}px`)
      // The margin above it was part of the way
      turn += target(page) - down()
      element.style.setProperty('--resume-turn', `${turn}px`)
      const real = own[places[index]!]
      if (!real) return
      real.dataset.pageStart = ''
      real.style.setProperty('--resume-turn', `${turn}px`)
    })
    const end = body.getBoundingClientRect().bottom - top
    return Math.max(page, Math.ceil((end - sheetHeight) / (sheetHeight + sheetGap))) + 1
  } finally {
    box.remove()
  }
}
