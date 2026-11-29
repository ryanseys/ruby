assert_normal_exit %q{
a = []
ms = "a".."k"
("A".."Z").each do |mod|
  mod = eval("module #{mod}; self; end")
  ms.each do |meth|
    iseq = RubyVM::InstructionSequence.compile("module #{mod}; def #{meth}; end; end")
    GC.stress = true
    iseq.eval
    GC.stress = false
  end
  o = Object.new.extend(mod)
  ms.each do |meth|
    o.send(meth)
  end
end
}, '[ruby-dev:39453]'

assert_normal_exit %q{
a = []
ms = "a".."k"
("A".."Z").each do |mod|
  mod = eval("module #{mod}; self; end")
  ms.each do |meth|
    GC.stress = true
    mod.module_eval {define_method(meth) {}}
    GC.stress = false
  end
  o = Object.new.extend(mod)
  ms.each do |meth|
    o.send(meth)
  end
end
}, '[ruby-dev:39453]'

# A GC that runs in a fiber must mark the C locals of the suspended fibers.
# On WebAssembly, Asyncify spills those locals into the fiber context instead
# of the machine stack. Here the Array#map result exists only in a C local
# of the root fiber.
assert_equal '[1, 2, 3]', %q{
  [1, 2, 3].map { |i| Fiber.new { GC.start }.resume; i }.inspect
}

# The same with Enumerator#next, which switches to the enumerator fiber for
# each element.
assert_equal '[[0, 1, 2]]', %q{
  e = Enumerator.new { |y| 3.times { |i| GC.start; y << i } }
  [1].map { a = []; loop { a << e.next }; a }.inspect
}
