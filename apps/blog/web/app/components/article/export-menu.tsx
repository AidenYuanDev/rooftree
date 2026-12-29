import { DownloadIcon, FileTextIcon, PrinterIcon } from 'lucide-react'
import { useRef, useState } from 'react'
import { useTranslation } from 'react-i18next'
import { toast } from 'sonner'
import { Button } from '~/components/ui/button'
import {
  DropdownMenu,
  DropdownMenuCheckboxItem,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from '~/components/ui/dropdown-menu'
import { errorMessage } from '~/i18n'
import { localePath } from '~/lib/lang'
import type { Post } from '~/lib/schemas'
import { useSiteName } from '~/lib/site-name'

type Work = (module: typeof import('~/lib/export')) => void | Promise<void>

// For the admin and the accounts it lets export (User.exports)
export function ExportMenu({ post }: { post: Post }) {
  const { t, i18n } = useTranslation()
  const site = useSiteName()
  const [running, setRunning] = useState(false)
  // Done once the menu is gone: while open, it hides the page from assistive technology, print included
  const chosen = useRef<Work | null>(null)
  const run = (work: Work) => {
    chosen.current = work
  }
  const print = () => {
    const lines = running ? { site, url: `${location.origin}${localePath(post.lang, `/posts/${post.slug}`)}` } : null
    run((module) => module.printPost(post.title, lines))
  }
  const onClosed = () => {
    const work = chosen.current
    chosen.current = null
    if (work) void import('~/lib/export').then(work).catch((error: unknown) => toast.error(errorMessage(i18n, error)))
  }
  return (
    <DropdownMenu>
      <DropdownMenuTrigger asChild>
        <Button type="button" variant="outline" size="xs">
          <DownloadIcon />
          {t('posts.export')}
        </Button>
      </DropdownMenuTrigger>
      <DropdownMenuContent align="end" className="w-auto whitespace-nowrap" onCloseAutoFocus={onClosed}>
        <DropdownMenuItem onSelect={() => run((module) => module.downloadMarkdown(post))}>
          <FileTextIcon />
          {t('posts.exportMarkdown')}
        </DropdownMenuItem>
        <DropdownMenuItem onSelect={print}>
          <PrinterIcon />
          {t('posts.exportPdf')}
        </DropdownMenuItem>
        <DropdownMenuSeparator />
        {/* Chosen before the PDF, so the menu stays open */}
        <DropdownMenuCheckboxItem checked={running} onCheckedChange={setRunning} onSelect={(event) => event.preventDefault()}>
          {t('posts.exportRunning')}
        </DropdownMenuCheckboxItem>
      </DropdownMenuContent>
    </DropdownMenu>
  )
}
