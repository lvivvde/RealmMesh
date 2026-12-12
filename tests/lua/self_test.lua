local lu = require("luaunit")

TestHarness = {}

function TestHarness:testRunsOnVendoredLua54()
    lu.assertEquals(_VERSION, "Lua 5.4")
end

function TestHarness:testLuaunitAssertionsWork()
    lu.assertEquals(1 + 1, 2)
    lu.assertNotEquals("a", "b")
    lu.assertIsTrue(1 < 2)
    lu.assertStrContains("realmmesh", "mesh")
end

function TestHarness:testTablesCompareDeeply()
    lu.assertEquals({ a = 1, b = { c = 2 } }, { a = 1, b = { c = 2 } })
end

os.exit(lu.LuaUnit.run())
