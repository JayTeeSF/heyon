#!/usr/bin/env ruby
# Generates ordinary Hey source with many distinct resolved call occurrences.

path = ARGV.fetch(0)
count = Integer(ARGV.fetch(1))

lines = ["import 'stdlib:Env'", '', 'fn probe()', '  return [']
count.times do |index|
  lines << "    Env.get('HEY_HIR_ARTIFACT_SCALE_#{index}'),"
end
lines.concat(['  ]', 'end', ''])
File.write(path, lines.join("\n"))
