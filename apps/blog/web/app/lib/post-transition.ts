import { useState } from 'react'
import { useViewTransitionState } from 'react-router'

// A post's title moves between a list and the post's page: while the page changes, the two carry the same
// view-transition-name (app.css, .post-title). to: the post's address. Only during its own navigation, or
// the title would stand out of the theme switch's circle too
export function usePostTitleStyle(to: string): React.CSSProperties | undefined {
  const moving = useViewTransitionState(to)
  return moving ? { viewTransitionName: `post-${to.split('/').pop()}`, viewTransitionClass: 'post-title' } : undefined
}

// The entrance of a post in a list, the index-th. None for the one whose title has just moved here (going
// back from it): it would land, then vanish until its turn to rise
export function usePostRise(to: string, index: number): { className?: string; style?: React.CSSProperties } {
  const moving = useViewTransitionState(to)
  const [landed] = useState(moving)
  return landed ? {} : { className: 'rise-in', style: { '--rise-index': Math.min(index, 8) } as React.CSSProperties }
}
