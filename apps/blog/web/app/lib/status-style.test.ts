import { splitUnit } from './status-style'

test("a value's unit is split off to be set smaller", () => {
  expect(splitUnit('12.5 KiB/s')).toEqual(['12.5', 'KiB/s'])
  expect(splitUnit('4.0%')).toEqual(['4.0', '%'])
  expect(splitUnit('13 µs')).toEqual(['13', 'µs'])
  expect(splitUnit('1,234')).toEqual(['1,234', ''])
})
