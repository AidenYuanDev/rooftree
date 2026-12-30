// Its files are fetched only for the characters of a resume in it
import '@fontsource-variable/noto-sans-sc'
import { type CSSProperties, useLayoutEffect, useRef, useState } from 'react'
import { MailIcon, PhoneIcon } from 'lucide-react'
import ReactMarkdown, { type Components } from 'react-markdown'
import remarkGfm from 'remark-gfm'
import { apiOrigin } from '~/lib/api'
import { rehypeResume } from '~/lib/resume'
import { paginate } from '~/lib/resume-pages'
import type { Lang, ResumeFont, ResumeTemplate } from '~/lib/schemas'

export interface SheetResume {
  lang: Lang
  template: ResumeTemplate
  font: ResumeFont
  name: string
  headline: string
  body: string
  phone: string | null
  email: string | null
  photo: string | null
}

// Anyone may write one: its links vouch for nobody and don't tell where they were followed from (a
// resume's own link is a secret). No pictures, which would tell another site who reads it
const components: Components = {
  a: ({ node: _node, ...props }) => <a {...props} target="_blank" rel="nofollow ugc noopener noreferrer" />,
}
const disallowed = ['img']

// A4 at 96 pixels an inch, and the width under which a sheet scaled down is too small to read
const sheetWidth = (210 * 96) / 25.4
const smallest = 600

// Puts the resume on its sheets, and those in the width there is: scaled down a little if need be; on a
// phone the text flows on one long sheet
function usePages(resume: SheetResume) {
  const ref = useRef<HTMLElement>(null)
  const [pages, setPages] = useState(1)
  const [width, setWidth] = useState(sheetWidth)
  const { lang, template, font, name, headline, body, phone, email, photo } = resume

  useLayoutEffect(() => {
    const update = () => {
      if (ref.current) setPages(paginate(ref.current))
    }
    update()
    // A font that comes later is wider or narrower. (Not in the tests' DOM)
    const fonts = document.fonts as FontFaceSet | undefined
    fonts?.addEventListener('loadingdone', update)
    return () => fonts?.removeEventListener('loadingdone', update)
  }, [lang, template, font, name, headline, body, phone, email, photo])

  useLayoutEffect(() => {
    const frame = ref.current?.parentElement
    if (!frame) return
    // 0: hidden, in the editor's other tab
    const update = () => setWidth((current) => frame.clientWidth || current)
    update()
    const observer = new ResizeObserver(update)
    observer.observe(frame)
    return () => observer.disconnect()
  }, [])

  return { ref, pages, flow: width < smallest, zoom: Math.min(1, width / sheetWidth) }
}

// A resume on its sheets of A4, bright by day and by night, as the PDF has it. The looks are in
// resume.css, by data-template and data-font
export function ResumeSheet({ resume }: { resume: SheetResume }) {
  const { lang, template, font, name, headline, body, phone, email, photo } = resume
  const { ref, pages, flow, zoom } = usePages(resume)
  return (
    <div className="resume-frame">
      <article
        ref={ref}
        data-resume
        data-template={template}
        data-font={font}
        data-flow={flow || undefined}
        lang={lang}
        className="resume"
        style={{ '--resume-pages': pages, '--resume-zoom': zoom } as CSSProperties}
      >
        {Array.from({ length: pages }, (_, page) => (
          <div key={page} aria-hidden className="resume-paper" style={{ '--resume-page': page } as CSSProperties} />
        ))}
        <header>
          <div className="resume-who">
            <h1>{name}</h1>
            {headline && <p className="resume-headline">{headline}</p>}
            {(phone || email) && (
              <p className="resume-contacts">
                {phone && (
                  <span>
                    <PhoneIcon aria-hidden />
                    {phone}
                  </span>
                )}
                {email && (
                  <a href={`mailto:${email}`}>
                    <MailIcon aria-hidden />
                    {email}
                  </a>
                )}
              </p>
            )}
          </div>
          {photo && <img src={`${apiOrigin}${photo}`} alt={name} className="resume-photo" />}
        </header>
        <div className="resume-body">
          <ReactMarkdown remarkPlugins={[remarkGfm]} rehypePlugins={[rehypeResume]} components={components} disallowedElements={disallowed}>
            {body}
          </ReactMarkdown>
        </div>
      </article>
    </div>
  )
}
