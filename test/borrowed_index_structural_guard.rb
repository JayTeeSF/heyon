# Qualification only: emitted LLVM regression oracle, never compiler authority.
module BorrowedIndexStructuralGuard
  def self.ended_borrow_drops(text)
    failures=[]
    text.scan(/^define .*?^}/m).each do |body|
      ended={}
      body.lines.each_with_index do |line,index|
        if (m=line.match(/call void @hey_llvm_json_index_borrow_end\(ptr [^,]+, ptr (%[\w.]+)\)/))
          ended[m[1]]=index
        end
        if (m=line.match(/call void @hey_llvm_(?:release_value_ptr|actor_value_release)\(ptr (%[\w.]+)\)/)) && ended.key?(m[1])
          failures << {function:body.lines.first.strip,register:m[1],end_line:ended[m[1]],drop_line:index}
        end
      end
    end
    failures
  end
end
if $PROGRAM_NAME==__FILE__
  text=File.read(ARGV.fetch(0));bad=BorrowedIndexStructuralGuard.ended_borrow_drops(text)
  puts "ended_borrow_drops=#{bad.size} #{bad.inspect}"
  exit(bad.empty? ? 0 : 1)
end
