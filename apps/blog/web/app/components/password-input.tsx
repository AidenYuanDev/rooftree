import { EyeIcon, EyeOffIcon } from 'lucide-react'
import { useState } from 'react'
import type * as React from 'react'
import { useTranslation } from 'react-i18next'
import { cn } from 'cn'
import { Input } from '~/components/ui/input'

/**
 * A password field with a button that shows it as plain text and hides it again. Takes what an
 * Input takes (react-hook-form's register included); its type is its own.
 */
export function PasswordInput({ className, ...props }: Omit<React.ComponentProps<'input'>, 'type'>) {
  const { t } = useTranslation()
  const [shown, setShown] = useState(false)
  const label = t(shown ? 'auth.hidePassword' : 'auth.showPassword')
  return (
    <div className="relative">
      <Input type={shown ? 'text' : 'password'} className={cn('pr-8', className)} {...props} />
      <button
        type="button"
        aria-label={label}
        title={label}
        aria-pressed={shown}
        disabled={props.disabled}
        // Keeps the focus, and the caret, in the field
        onMouseDown={(event) => event.preventDefault()}
        onClick={() => setShown((value) => !value)}
        className="absolute inset-y-0 right-0 flex w-8 items-center justify-center rounded-r-lg text-muted-foreground outline-none hover:text-foreground focus-visible:ring-3 focus-visible:ring-ring/50 disabled:pointer-events-none disabled:opacity-50 [&_svg]:size-4"
      >
        {shown ? <EyeOffIcon /> : <EyeIcon />}
      </button>
    </div>
  )
}
