import { test, expect, render, screen, press, cleanup } from "bun:test";
import { App } from "./App";

test("counter renders initial state and updates via press", () => {
  render(() => <App />);

  expect(screen.getByText("cppsh counter")).toBeTruthy();
  expect(screen.getByTestId("count-value").text).toBe("0");

  press(screen.getByText("+1"));
  press(screen.getByText("+1"));
  expect(screen.getByTestId("count-value").text).toBe("2");
  expect(screen.getByText("Recent values: 2")).toBeTruthy();

  press(screen.getByText("−1"));
  press(screen.getByText("−1"));
  press(screen.getByText("−1"));
  expect(screen.getByTestId("count-value").text).toBe("-1");
  expect(screen.getByText("Negative territory!")).toBeTruthy();

  // Unmounting removes the tree cleanly.
  cleanup();
  expect(screen.queryByTestId("count-value")).toBeNull();
});
