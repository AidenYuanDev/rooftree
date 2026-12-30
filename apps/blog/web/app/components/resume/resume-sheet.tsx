import { MailIcon, PhoneIcon } from 'lucide-react'
import ReactMarkdown, { type Components } from 'react-markdown'
import remarkGfm from 'remark-gfm'
import { apiOrigin } from '~/lib/api'
import { rehypeResume } from '~/lib/resume'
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

// A resume on its sheet of paper, white by day and by night, as the PDF has it. The looks are in
// resume.css, by data-template and data-font
export function ResumeSheet({ resume }: { resume: SheetResume }) {
  const { lang, template, font, name, headline, body, phone, email, photo } = resume
  return (
    <article data-resume data-template={template} data-font={font} lang={lang} className="resume">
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
  )
}
